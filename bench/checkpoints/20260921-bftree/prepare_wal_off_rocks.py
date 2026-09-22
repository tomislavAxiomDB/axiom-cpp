#!/usr/bin/env python3
"""Freeze the qualified WAL-off Rocks A launcher; no launch/device mutation."""
import argparse
import json
import pathlib
import shutil
import subprocess
import tempfile

from prepare_wal_off_axiom import digest, replace_once, require

REPO = pathlib.Path('/home/ubuntu/axiom-main')
OLD = pathlib.Path('/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm')
BASE = OLD / 'runs/rocks-A.g9bTpSAW'


def main(build):
    summary = json.loads((build / 'build-summary.json').read_text())
    require(summary['state'] == 'PASS' and summary['wal_disabled_supported'] is True and
            summary['cache_bytes'] == 65536 and summary['core_rebuilt'] is False and
            summary['native_rebuilt'] is False, 'unqualified Rocks WAL-off build')
    subprocess.run(['sha256sum', '-c', 'output.sha256'], cwd=build,
                   check=True, stdout=subprocess.DEVNULL)
    require(digest(build / 'ycsb') == summary['ycsb_sha256'], 'binary changed after gate')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-rocks-wal-off-5b.20260921.', dir='/home/ubuntu'))
    for sub in ('runs', 'bin', 'provenance'):
        (root / sub).mkdir()
    for source, name in ((build / 'ycsb', 'bin/rocks-ycsb'),
                         (REPO / 'bench/validate_ycsb_5b.py', 'validate.py'),
                         (BASE / 'workload.properties', 'storage_pool_ycsb.properties'),
                         (BASE / 'sample_process_rss.sh', 'sample_process_rss.sh'),
                         (BASE / 'sample_process_system_io.sh', 'sample_process_system_io.sh'),
                         (build / 'build-summary.json', 'provenance/build-summary.json'),
                         (build / 'wal-option-only.patch', 'provenance/wal-option-only.patch')):
        shutil.copy2(source, root / name)
    runner = (BASE / 'runner.sh').read_text()
    runner = replace_once(runner, 'study=' + str(OLD), 'study=' + str(root))
    runner = runner.replace('axiom-ycsb-range-e-5b64-', 'axiom-ycsb-range-e-waloff5b-')
    runner = replace_once(runner, 'engine=$2; letter=$3; operations=$4; predecessor=$5\n',
        'engine=$2; letter=$3; operations=$4; predecessor=$5\n'
        '    [[ $engine == rocks && $letter == A && $operations == 1000000000 ]] || fail unrequested-arm\n')
    runner = replace_once(runner, '-p rocksdb.wal_bytes_per_sync=0 -p rocksdb.sync=false',
                           '-p rocksdb.disable_wal=true -p rocksdb.wal_bytes_per_sync=0 -p rocksdb.sync=false')
    runner = replace_once(runner, 'run.log --telemetry > summary.json',
                           'run.log --telemetry --wal-disabled > summary.json')
    runner = runner.replace('qualified-rocksdb-64KiB-adapter-unchanged',
                            'qualified-rocksdb-64KiB-adapter-explicit-WAL-off')
    (root / 'runner.sh').write_text(runner)
    (root / 'provenance/binaries.sha256').write_text(
        f'{digest(root / "bin/rocks-ycsb")}  {root}/bin/rocks-ycsb\n')
    (root / 'decision-record.md').write_text(
        '# Explicit WAL-off RocksDB A\n\nFresh 5B/1B A;16/96 clients;64KiB microcache. '
        'Pinned native library and original YCSB core objects; only the adapter WAL option/test changed. '
        'Native WriteOptions.disableWAL=true, sync=false. '
        'All prior engine knobs, O_DIRECT data I/O, unlimited descriptors and measured '
        'WaitForCompact cleanup remain unchanged.\n\n'
        'Only fresh campaign-owned NVMe1 directories are created. Nothing is deleted. '
        'The original 1.5TiB startup free-space check remains; if unavailable, obtain '
        'explicit approval for exact disposable payload retirement rather than erase old results.\n')
    inputs = [p for p in root.rglob('*') if p.is_file()]
    (root / 'prepared-inputs.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in sorted(inputs)))
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    launch = ['/usr/bin/bash', str(root / 'runner.sh'), '--launch', 'rocks', 'A', '1000000000', '-']
    (root / 'prepared.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        root=str(root), argv=launch, wal_enabled=False, cache_bytes=65536,
        records=5000000000, operations=1000000000, build=str(build)), indent=2) + '\n')
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), argv=launch), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=pathlib.Path)
    main(parser.parse_args().build)
