#!/usr/bin/env python3
"""Relink only the explicit-WAL adapter against the qualified microcache build.

Never rebuild RocksDB or the YCSB core. Run between benchmark arms, not during
one. All sources, test results and binary provenance are retained on root.
"""
import hashlib
import json
import pathlib
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-cpp')
ARCHIVE = pathlib.Path('/home/ubuntu/axiom-5b-af-microcache64.20260918.owWgH9vN/provenance')
YCSB = REPO / 'third_party/YCSB-cpp'
BASE = YCSB / 'build-rocks-jemalloc-o3'
INSTALL = REPO / 'third_party/rocksdb-jemalloc-o3-install'
NATIVE_SHA = 'c68ea1f7cd2a41fe49d460c0b284ace837f24c8c049bda6ad61f2e2e7b00f8d3'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def main():
    active = subprocess.run(['pgrep', '-x', 'ycsb|axiom-cpp|fio|db_bench|splinterdb_test'],
                            capture_output=True, text=True)
    require(active.returncode == 1, 'refuse compilation/test while a benchmark exists')
    require(digest(INSTALL / 'lib/librocksdb.a') == NATIVE_SHA, 'native RocksDB archive changed')
    expected = {pathlib.Path(line.split(None, 1)[1]).name: line.split()[0]
                for line in (ARCHIVE / 'input-sha256.txt').read_text().splitlines()}
    for path in (ARCHIVE / 'qualified-core').glob('*.o'):
        require(digest(path) == expected[path.name], 'qualified YCSB core changed: ' + path.name)
    for name in ('rocksdb_db.cc', 'rocksdb_db.h', 'test_rocks_microcache.cc'):
        require(digest(ARCHIVE / 'source' / name) == expected[name], 'baseline source changed')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-rocks-wal-off-build.20260921.',
                                       dir='/home/ubuntu'))
    print(root, flush=True)
    source = root / 'source'
    (source / 'rocksdb').mkdir(parents=True)
    shutil.copytree(ARCHIVE / 'qualified-core', root / 'qualified-core')
    for name in ('rocksdb_db.cc', 'rocksdb_db.h'):
        shutil.copy2(YCSB / 'rocksdb' / name, source / 'rocksdb' / name)
    shutil.copy2(REPO / 'bench/test_rocks_microcache.cc', source / 'test_rocks_microcache.cc')
    shutil.copy2(__file__, source / 'build_rocks_wal_off.py')
    patch = ''
    for name, target in (('rocksdb_db.cc', source / 'rocksdb/rocksdb_db.cc'),
                         ('rocksdb_db.h', source / 'rocksdb/rocksdb_db.h'),
                         ('test_rocks_microcache.cc', source / 'test_rocks_microcache.cc')):
        diff = subprocess.run(['diff', '-u', '--label', 'a/' + name, '--label', 'b/' + name,
                               str(ARCHIVE / 'source' / name), str(target)],
                              capture_output=True, text=True)
        require(diff.returncode in (0, 1), 'source delta capture failed')
        patch += diff.stdout
    (root / 'wal-option-only.patch').write_text(patch)
    core = [root / 'qualified-core' / (name + '.cc.o') for name in
            ('acknowledged_counter_generator', 'basic_db', 'core_workload', 'db_factory', 'measurements')]
    hdr = BASE / 'HdrHistogram_c/src/libhdr_histogram_static.a'
    flags = ['-O3', '-DNDEBUG', '-std=gnu++17', '-DHDRMEASUREMENT', '-pthread',
             '-I' + str(source), '-I' + str(YCSB), '-I' + str(YCSB / 'HdrHistogram_c/include'),
             '-isystem', str(INSTALL / 'include')]
    libs = [str(INSTALL / 'lib/librocksdb.a'), '-ldl', '-lz', '-lbz2', str(hdr),
            '-ljemalloc', '-lgflags', '-lsnappy', '-lbz2', '-llz4', '-lzstd', '-lz', '-lm', '-lrt', '-pthread']
    inputs = [*sorted(p for p in source.rglob('*') if p.is_file()),
              *sorted((root / 'qualified-core').glob('*.o')), INSTALL / 'lib/librocksdb.a', hdr]
    (root / 'input.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in inputs))
    commands = [
        ['/usr/bin/c++', *flags, '-c', str(source / 'rocksdb/rocksdb_db.cc'), '-o', str(root / 'adapter.o')],
        ['/usr/bin/c++', *flags, '-c', str(source / 'test_rocks_microcache.cc'), '-o', str(root / 'test.o')],
        ['/usr/bin/c++', '-O3', '-DNDEBUG', *map(str, core), str(root / 'qualified-core/ycsbc.cc.o'),
         str(root / 'adapter.o'), '-o', str(root / 'ycsb'), *libs],
        ['/usr/bin/c++', '-O3', '-DNDEBUG', *map(str, core), str(root / 'test.o'),
         str(root / 'adapter.o'), '-o', str(root / 'test_rocks_microcache'), *libs],
    ]
    (root / 'build-commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    with (root / 'build.log').open('x') as log:
        for command in commands:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
    with (root / 'test.log').open('x') as log:
        subprocess.run([str(root / 'test_rocks_microcache')], stdout=log,
                       stderr=subprocess.STDOUT, check=True, timeout=90)
    test_log = (root / 'test.log').read_text()
    require('rocks microcache tests PASS' in test_log and
            'WAL_POLICY_TEST disabled=1' in test_log and
            'WAL_POLICY_TEST disabled=0' in test_log, 'missing WAL/cache test result')
    summary = dict(state='PASS', root=str(root), native_sha256=NATIVE_SHA,
                   wal_disabled_supported=True, default_wal_enabled=True,
                   cache_bytes=65536, core_rebuilt=False, native_rebuilt=False,
                   ycsb_sha256=digest(root / 'ycsb'))
    (root / 'build-summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    outputs = [root / name for name in ('ycsb', 'test_rocks_microcache', 'wal-option-only.patch',
                                        'build.log', 'test.log', 'build-summary.json')]
    (root / 'output.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in outputs))
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    main()
