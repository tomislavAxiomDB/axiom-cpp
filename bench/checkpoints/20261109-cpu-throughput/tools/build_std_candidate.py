"""Build and check the std-cost/direct-handle candidate after the RAID control.

Never run a compiler, linker, or fixture concurrently with a benchmark.
Frozen O3 flags, dependencies and unchanged core objects come from the qualified
control; all changed implementations and their headers are frozen below.
"""
from pathlib import Path
import hashlib
import json
import os
import resource
import shutil
import subprocess
import sys

record = Path('/home/ubuntu/axiom-cpu-repair-20261109')
scratch = Path('/tmp/axiom-cpu-repair-20261109')
repo = Path('/home/ubuntu/axiom-relational-layer')
control = Path('/mnt/axiom-artifacts/cpu-repair-20261109/5b-raid1x-v1')
out = scratch / 'std-candidate'
logs = record / 'std-build'
inputs = scratch / 'inputs'
baseline = '/mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-v1'


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main(resume_test=None):
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    state = json.loads((control / 'status.json').read_text())
    assert state['state'] == 'PASS', 'RAID control is incomplete'
    plan = json.loads((control / 'bundle/plan.json').read_text())
    assert subprocess.check_output(['systemctl', '--user', 'show', plan['unit'],
        '-p', 'MainPID', '--value'], text=True).strip() == '0', 'RAID controller remains active'
    assert subprocess.run(['pgrep', '-x', 'ycsb|fio|db_bench|order_comparison|tar|zstd'],
        capture_output=True).returncode == 1, 'Competing measured or archival work'
    if resume_test:
        assert out.is_dir() and not (logs / 'PASS').exists()
    else:
        assert not out.exists(), 'Candidate already exists; inspect failure before resuming'
        out.mkdir(); logs.mkdir(exist_ok=True)
    sources = ['database', 'database_scan', 'memtable', 'trl_map', 'physical_run_lifetime']
    headers = ['database.h', 'memtable.h', 'trl_map.h', 'physical_run_lifetime.h', 'scan_merge_heap.h']
    frozen = {}
    for name in headers:
        if not resume_test: shutil.copy2(repo / 'include' / name, out / name)
        assert digest(repo / 'include' / name) == digest(out / name), name
        frozen['include/' + name] = digest(out / name)
    for name in sources:
        if not resume_test: shutil.copy2(repo / 'src' / (name + '.cpp'), out / (name + '.cpp'))
        assert digest(repo / 'src' / (name + '.cpp')) == digest(out / (name + '.cpp')), name
        frozen['src/' + name + '.cpp'] = digest(out / (name + '.cpp'))
    # Quoted fixture includes must follow the frozen test sources, rather than
    # relying on their former repository directory being on the include path.
    for name in ['background_error_fixture.h']:
        shutil.copy2(repo / 'tests' / name, out / name)
        frozen['tests/' + name] = digest(out / name)
    base_library = scratch / 'route-candidate/libaxiom_core.a'
    (logs / 'source-manifest.json').write_text(json.dumps(dict(
        source_files=frozen, qualified_control=str(control),
        base_library=str(base_library), base_library_sha256=digest(base_library)), indent=2) + '\n')

    def remap(value):
        if value.startswith('-I'): return '-I' + str(inputs) + value[2:]
        if value.startswith('/') and not value.startswith('/usr/'): return str(inputs) + value
        return value

    compile_args = json.loads((record / 'compile-baseline.json').read_text())
    flags = [remap(v) for v in compile_args[:compile_args.index('-c')]]
    flags.insert(1, '-I' + str(out))
    assert '-O3' in flags and '-DNDEBUG' in flags
    link = json.loads((record / 'link-baseline.json').read_text())
    libraries = [remap(v) for v in link[link.index(baseline + '/libaxiom_core.a'):]]
    libraries[0] = str(out / 'libaxiom_core.a')
    env = dict(os.environ, TMPDIR=str(out), MALLOC_ARENA_MAX='16')
    for key in list(env):
        if key.startswith('AXIOM_'): del env[key]

    def run(name, command, timeout=300):
        (logs / (name + '.command.json')).write_text(json.dumps(command, indent=2) + '\n')
        with (logs / (name + '.log')).open('w') as stream:
            result = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT,
                                    env=env, timeout=timeout)
        print(name, 'exit', result.returncode, flush=True)
        if result.returncode:
            print((logs / (name + '.log')).read_text()[-6000:], flush=True)
            raise RuntimeError(name)

    if not resume_test:
        shutil.copy2(base_library, out / 'libaxiom_core.a')
        for name in sources:
            obj = out / (name + '.cpp.o')
            run(name + '-build', [*flags, '-c', str(out / (name + '.cpp')), '-o', str(obj)], 900)
            run(name + '-archive', ['ar', 'r', str(out / 'libaxiom_core.a'), str(obj)])
    tests = [
        ('test_trl_read_candidates', []),
        ('test_trl_read_failure', ['-Wl,--wrap=rinne_pin_and_translate_v14', '-Wl,--wrap=rinne_release_v14']),
        ('test_trl_value_visibility', ['-Wl,--wrap=sched_yield']),
        ('test_trl_lazy_widen', []),
        ('test_physical_run_lifetime', []),
        ('test_database_file_lifetime', []),
        ('test_point_read_owner_release', ['-Wl,--wrap=pread']),
        ('test_scan_empty_owner_release', ['-Wl,--wrap=pread']),
        ('test_get_record_corruption', ['-Wl,--wrap=pread']),
        ('test_invariant_policy', ['-Wl,--wrap=pread']),
        ('test_uring_completion_identity', ['-Wl,--wrap=io_uring_submit',
            '-Wl,--wrap=io_uring_submit_and_wait', '-Wl,--wrap=io_uring_queue_exit',
            '-Wl,--wrap=_ZN5axiom7storage8IsPoolFdEi',
            '-Wl,--wrap=_ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE']),
        ('test_database_snapshots', []),
        ('test_database_get_sequence', []),
        ('test_metadata_incarnation_failure', []),
        ('test_scan_session', []),
        ('test_database_scan_bounds', []),
    ]
    assert resume_test is None or resume_test in [name for name, extra in tests]
    resuming = resume_test is not None
    for name, extra in tests:
        source = out / (name + '.cpp')
        if resuming and name != resume_test:
            assert digest(source) == digest(repo / 'tests' / (name + '.cpp')), name
            frozen['tests/' + name + '.cpp'] = digest(source)
            continue
        resuming = False
        shutil.copy2(repo / 'tests' / (name + '.cpp'), source)
        frozen['tests/' + name + '.cpp'] = digest(source)
        run(name + '-build', [*flags, str(source), *libraries, *extra, '-o', str(out / name)])
        run(name, [str(out / name)])
    source = out / 'test_database_scan.cpp'
    shutil.copy2(repo / 'tests/test_database_scan.cpp', source)
    frozen['tests/test_database_scan.cpp'] = digest(source)
    run('test_database_scan-build', [*flags, str(source), *libraries,
                                    '-o', str(out / 'test_database_scan')])
    run('uncached-and-cached-descriptor-independence',
        [str(out / 'test_database_scan'), '--check-cached-scan-descriptor'])
    run('mixed-cache-wave-results',
        [str(out / 'test_database_scan'), '--check-small-cache'])
    (logs / 'tested-source-files.json').write_text(json.dumps(frozen, indent=2) + '\n')
    new_link = [remap(v) for v in link]
    new_link[new_link.index('-o') + 1] = str(out / 'ycsb')
    new_link[new_link.index(str(inputs) + baseline + '/libaxiom_core.a')] = libraries[0]
    run('ycsb-link', new_link)
    (logs / 'PASS').write_text('Focused correctness gates passed. Representative CPU/throughput benefit NOT YET VERIFIED.\n')
    (logs / 'binary.json').write_text(json.dumps(dict(path=str(out / 'ycsb'),
        sha256=digest(out / 'ycsb')), indent=2) + '\n')


if __name__ == '__main__':
    assert len(sys.argv) in (1, 3)
    if len(sys.argv) == 3: assert sys.argv[1] == '--resume-test'
    main(sys.argv[2] if len(sys.argv) == 3 else None)
