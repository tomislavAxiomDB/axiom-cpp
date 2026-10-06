#!/usr/bin/env python3
"""Run fixed range qualifications or one candidate; caller holds benchmark flock."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

from run_batch_cases import ENVIRONMENT, save, utc
from validate_range_delete import validate

QUALIFICATION = [
    ('uneven', 1009, 3, 17, 128, 24),
    ('wide-empty-values', 257, 4, 10000, 0, 32),
    ('single-key-ranges', 101, 1, 1, 8, 8),
    ('compaction', 100003, 3, 997, 128, 24),
]


def run(root, binary, digest, case):
    name, records, groups, width, value_bytes, memtable_mib = case
    directory = root / name
    directory.mkdir()
    command = [str(binary), '--db', str(directory / 'db'), '--records', str(records),
               '--groups', str(groups), '--width', str(width), '--value-bytes', str(value_bytes),
               '--memtable-mib', str(memtable_mib)]
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith('AXIOM_') and key not in ('LD_PRELOAD', 'MALLOC_CONF')}
    environment.update(ENVIRONMENT)
    expected = {'db': str(directory / 'db'), 'records': records, 'groups': groups, 'width': width,
                'value_bytes': value_bytes, 'memtable_bytes': memtable_mib << 20,
                'cache_bytes': 0, 'wal': 'off'}
    save(directory / 'expected.json', expected)
    status = {'case': name, 'state': 'STARTING', 'started_utc': utc(),
              'command': command, 'environment': ENVIRONMENT, 'binary_sha256': digest}
    save(directory / 'status.json', status)
    with (directory / 'output.jsonl').open('x') as output, (directory / 'engine.log').open('x') as log:
        process = subprocess.Popen(command, env=environment, stdout=output, stderr=log)
        status.update(state='RUNNING', native_pid=process.pid)
        status['native_start_ticks'] = Path(f'/proc/{process.pid}/stat').read_text().rsplit(')', 1)[1].split()[19]
        save(directory / 'status.json', status)
        print(json.dumps({'case': name, 'state': 'RUNNING', 'pid': process.pid}), flush=True)
        code = process.wait()
    status.update(returncode=code, finished_utc=utc(), state='NATIVE_COMPLETE')
    save(directory / 'status.json', status)
    if code:
        status['state'] = 'FAILED'
        save(directory / 'status.json', status)
        raise RuntimeError(f'{name}: native exit {code}; evidence retained at {directory}')
    try:
        result = validate(directory / 'output.jsonl', expected)
    except Exception:
        status['state'] = 'VALIDATION_FAILED'
        save(directory / 'status.json', status)
        raise
    save(directory / 'validation.json', result)
    status['state'] = 'PASS'
    save(directory / 'status.json', status)
    print(json.dumps({'case': name, 'state': 'PASS', 'max_rss_kib': result['max_rss_kib']}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('packet', type=Path)
    parser.add_argument('mode', choices=('qualify', 'representative'))
    args = parser.parse_args()
    root = args.packet.resolve()
    binary = root / 'axiom-range-delete'
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    manifest = json.loads((root / 'manifest.json').read_text())
    if manifest['binary_sha256'] != digest:
        raise RuntimeError('exported binary differs from its manifest')
    if args.mode == 'representative':
        for case in QUALIFICATION:
            status = json.loads((root / case[0] / 'status.json').read_text())
            if status['state'] != 'PASS' or status['binary_sha256'] != digest:
                raise RuntimeError('all qualification cases must pass with this binary')
        cases = [('representative', 1000000, 4, 10000, 128, 64)]
    else:
        cases = QUALIFICATION
    for case in cases:
        run(root, binary, digest, case)


if __name__ == '__main__':
    main()
