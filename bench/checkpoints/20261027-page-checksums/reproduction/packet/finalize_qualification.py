"""Record the final-source correctness gates before any representative build."""
from pathlib import Path
import datetime, fcntl, hashlib, json, shutil, subprocess
import candidate_guards as guards

P = Path(__file__).resolve().parent
S = Path('/mnt/nvme1/axiom-page-checksums.20261027')
def read(path): return json.loads(path.read_text())
def digest(path): return hashlib.sha256(path.read_bytes()).hexdigest()
def write(path, value): path.write_text(json.dumps(value, indent=2) + '\n')

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    guards.verify_sources()
    source_sha = digest(P/'candidate-manifest.json')
    steps, receipts = [], {}
    for mode in ('release', 'sanitizer'):
        path = P/('qualification-' + mode + '.json')
        report = read(path)
        assert report['state'] == 'PASS'
        assert report['source_manifest_sha256'] == source_sha
        assert len(report['selected_tests']) == 107
        assert all(step['returncode'] == 0 for step in report['steps'])
        steps.extend(dict(step, name=mode + '-' + step['name']) for step in report['steps'])
        receipts[str(path)] = digest(path)
        destination = P/('build-provenance-' + mode)
        destination.mkdir(exist_ok=True)
        for relative in ('CMakeCache.txt', 'compile_commands.json', 'Testing/Temporary/LastTest.log', 'CMakeFiles/axiom_core.dir/flags.make'):
            shutil.copy2(S/('build-' + mode)/relative, destination/Path(relative).name)
    path = P/'compatibility-final/compatibility.json'
    compat = read(path)
    assert compat['state'] == 'PASS' and len(compat['cases']) == 4
    assert all(case['state'] == 'PASS' for case in compat['cases'])
    assert compat['candidate_core_sha256'] == digest(S/'build-release/libaxiom_core.a')
    receipts[str(path)] = digest(path)
    steps.append({'name': 'final-core-old-new-format-compatibility', 'returncode': 0, 'report': str(path)})
    check = subprocess.run(['git', 'diff', '--check'], cwd=guards.W, capture_output=True, text=True)
    (P/'diff-check.log').write_text(check.stdout + check.stderr)
    assert check.returncode == 0
    steps.append({'name': 'diff-check', 'returncode': check.returncode})
    write(P/'qualification-status.json', {'state': 'PASS', 'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'source_manifest_sha256': source_sha, 'steps': steps, 'receipts': receipts, 'release_tests': 107, 'sanitizer_tests': 107, 'compatibility_cases': 4})
    status = read(P/'status.json')
    status.update(state='QUALIFIED_BUILDING_BENCHMARKS', utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), qualification='PASS: 107 release + 107 ASan/UBSan checks and four final-core compatibility cases')
    write(P/'status.json', status)
    checkpoint = guards.W/'bench/checkpoints/20261027-page-checksums/status.json'
    assert str(checkpoint.relative_to(guards.W)) not in read(P/'candidate-manifest.json')['files']
    write(checkpoint, status)
    print('PASS final-source correctness gates recorded; representative performance remains pending')
