#!/usr/bin/env python3
"""One bounded WAL-off A correctness/reopen check; never opens raw storage."""
import fcntl
import hashlib
import json
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent
BASE = pathlib.Path('/home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A/runs/A')


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def main():
    from validate import check_log
    subprocess.run(['sha256sum', '-c', 'input.sha256'], cwd=ROOT,
                   check=True, stdout=subprocess.DEVNULL)
    plan = json.loads((ROOT / 'launch.json').read_text())
    expected = {}
    for name, default in (('cache', 6144), ('memtable', 192), ('checkpoint', 4352)):
        value = plan.get(name + '_bytes', default * 2**20)
        require(type(value) is int and value > 0 and value % 2**20 == 0,
                'invalid planned ' + name + ' size')
        expected[name + '_mib'] = value // 2**20
    result = ROOT / 'qualification'
    result.mkdir()  # Never retry into a partially used fixture.
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='splinter-wal-off-A-gate.', dir='/mnt/nvme1'))
    database = scratch / 'database'
    (result / 'scratch-path.txt').write_text(str(scratch) + '\n')
    environment = {k: v for k, v in os.environ.items() if not
                   (k.startswith('AXIOM_') or k in
                    ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_ARENA_MAX', 'MALLOC_CONF'))}
    environment.update(LD_LIBRARY_PATH=str(ROOT), LC_ALL='C', TZ='UTC')
    libraries = subprocess.check_output(['ldd', str(ROOT / 'ycsb')], env=environment, text=True)
    require(f'libsplinterdb.so => {ROOT}/libsplinterdb.so ' in libraries, 'wrong native library')
    (result / 'ldd.txt').write_text(libraries)
    argv = shlex.split((BASE / 'command.txt').read_text())
    argv[0] = str(ROOT / 'ycsb')
    argv[argv.index('-P') + 1] = str(ROOT / 'workload.properties')
    changes = {'recordcount': '1000000', 'operationcount': '100000',
               'status.interval': '1', 'splinterdb.dbpath': str(database),
               'splinterdb.use_log': 'false',
               **{'splinterdb.' + name + '_mb': str(expected[name + '_mib'])
                  for name in ('cache', 'memtable', 'checkpoint')}}
    observed = set()
    for index, value in enumerate(argv):
        if index and argv[index - 1] == '-p':
            key = value.split('=', 1)[0]
            if key in changes:
                require(key not in observed, 'duplicate property ' + key)
                argv[index] = key + '=' + changes[key]
                observed.add(key)
    require(observed == set(changes), 'baseline command missing a required override')
    (result / 'command.txt').write_text(shlex.join(argv) + '\n')
    with (result / 'run.log').open('x') as stream:
        subprocess.run(['/usr/bin/time', '-v', '-o', str(result / 'time.log'), *argv],
                       env=environment, stdout=stream, stderr=subprocess.STDOUT,
                       check=True, timeout=180)
    with (result / 'run.log').open() as stream:
        report = check_log(stream, 'A', 1000000, 100000, str(database),
                           wal_enabled=False, **expected)
    report.update(qualification_only=True, scratch=str(scratch))
    (result / 'fresh-result.json').write_text(json.dumps(report, indent=2) + '\n')
    lines = []
    for path in sorted(result.iterdir()):
        if path.is_file():
            with path.open('rb') as stream:
                digest = hashlib.file_digest(stream, 'sha256').hexdigest()
            lines.append(f'{digest}  {path}\n')
    (result / 'fresh-results.sha256').write_text(''.join(lines))
    print(json.dumps(dict(validation='PASS', qualification_only=True, wal_enabled=False,
                          records=1000000, operations=100000, root=str(result)), indent=2))


if __name__ == '__main__':
    with pathlib.Path('/mnt/nvme1/.axiom-benchmark.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|splinterdb_test'],
                               stdout=subprocess.DEVNULL).returncode == 1, 'competing benchmark')
        main()
