#!/usr/bin/env python3
"""Run fixed batch qualification or one candidate measurement under benchmark flock.

The packet must contain an exported axiom-batch-replace binary and manifest.json.
Each case gets a new retained directory. Failed cases are never overwritten.
"""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess

from validate_batch_write import validate

QUALIFICATION = [
    ('two-operation', 1, 1, 17, 8, 8),
    ('mixed-groups', 3, 5, 19, 128, 24),
    ('no-rounds', 2, 7, 0, 128, 16),
]
ENVIRONMENT = {
    'TMPDIR': '/mnt/nvme1', 'MALLOC_ARENA_MAX': '16',
    'AXIOM_OPTIONAL_COMPACTION_MODE': 'paced',
    'AXIOM_ROUTE_STREAMING': '1', 'AXIOM_PRETERMINAL_FOLD': '1',
    'AXIOM_ROLLING_OVERSIZED_FOLD': '1', 'AXIOM_EXACT_COHORT_CARRY': '1',
    'AXIOM_PACE_COALESCE': '1', 'AXIOM_PACE_COMPENSATE': '1',
    'AXIOM_ROUTE_INNER_PARALLEL': '1', 'AXIOM_IO_SCHED_MODE': 'off',
}


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n')


def run(root, binary, digest, case):
    name, workers, rows, rounds, value_bytes, memtable_mib = case
    directory = root / name
    directory.mkdir()
    command = [str(binary), '--db', str(directory / 'db'), '--workers', str(workers),
               '--rows', str(rows), '--rounds', str(rounds), '--value-bytes', str(value_bytes),
               '--memtable-mib', str(memtable_mib), '--cache-mib', '0']
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith('AXIOM_') and key not in ('LD_PRELOAD', 'MALLOC_CONF')}
    environment.update(ENVIRONMENT)
    expected = {'db': str(directory / 'db'), 'workers': workers, 'rows': rows, 'rounds': rounds,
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
    binary = root / 'axiom-batch-replace'
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    manifest = json.loads((root / 'manifest.json').read_text())
    if manifest['binary_sha256'] != digest:
        raise RuntimeError('exported binary differs from its manifest')
    if args.mode == 'representative':
        for case in QUALIFICATION:
            status = json.loads((root / case[0] / 'status.json').read_text())
            if status['state'] != 'PASS' or status['binary_sha256'] != digest:
                raise RuntimeError('all qualification cases must pass with this binary')
        cases = [('representative', 4, 16, 1024, 128, 64)]
    else:
        cases = QUALIFICATION
    for case in cases:
        run(root, binary, digest, case)


if __name__ == '__main__':
    main()
