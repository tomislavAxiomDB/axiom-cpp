#!/usr/bin/env python3
"""Reduce a failing model trace, preserving its exact reported error.

Every attempted replay gets a fresh artifact directory. Timeouts, signals and
different errors do not count as reproductions. Requires an existing failure.
"""
import argparse
import copy
import fcntl
import json
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--failed-case', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--attempt-limit', type=int, required=True)
    parser.add_argument('--timeout-seconds', type=float, required=True)
    args = parser.parse_args()
    if args.attempt_limit <= 0 or args.timeout_seconds <= 0:
        parser.error('positive replay budget and timeout required')
    original = args.failed_case.resolve()
    trace = json.loads((original / 'trace.json').read_text())
    failure = json.loads((original / 'failure.json').read_text())
    if failure.get('state') != 'FAILED' or not isinstance(failure.get('error'), str):
        parser.error('input is not a recorded model failure')
    signature = failure['error'].replace(str(original), '<CASE>')
    args.output.mkdir(parents=True, exist_ok=False)
    records = []
    def save(best, finished=False, reproduced=True):
        (args.output / 'minimized.json').write_text(json.dumps(best, indent=2) + '\n')
        (args.output / 'status.json').write_text(json.dumps({'state': ('COMPLETE' if reproduced else 'NOT_REPRODUCED') if finished else 'RUNNING',
            'original_operations': len(trace['operations']), 'retained_operations': len(best['operations']),
            'error_signature': signature, 'attempts': records, 'minimality_proven': False,
            'scope': 'Bounded chunk reduction, preserving the exact failure; not proof of global minimality.'}, indent=2) + '\n')
    def reproduces(candidate):
        attempt = args.output / f'attempt-{len(records)+1:04d}'
        attempt.mkdir(); script = attempt / 'trace.json'; case = attempt / 'case'
        script.write_text(json.dumps(candidate, indent=2) + '\n')
        record = {'path': str(attempt), 'operations': len(candidate['operations'])}
        try:
            with (attempt / 'native.log').open('x') as log:
                result = subprocess.run([str(args.binary.resolve()), '--replay', str(script), '--root', str(case)],
                    stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout_seconds)
            record['exit'] = result.returncode
            path = case / 'failure.json'
            observed = json.loads(path.read_text()) if path.exists() else {}
            record['same_failure'] = result.returncode == 1 and observed.get('state') == 'FAILED' and \
                observed.get('error', '').replace(str(case), '<CASE>') == signature
        except subprocess.TimeoutExpired:
            record.update(timed_out=True, same_failure=False)
        records.append(record)
        return record['same_failure']
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        best = copy.deepcopy(trace); save(best)
        if not reproduces(best):
            save(best, finished=True, reproduced=False)
            raise SystemExit('Original failure did not reproduce; preserved the full trace.')
        pieces = 2
        while len(best['operations']) > 1 and len(records) < args.attempt_limit:
            width = (len(best['operations']) + pieces - 1) // pieces
            reduced = False
            for begin in range(0, len(best['operations']), width):
                if len(records) >= args.attempt_limit: break
                candidate = copy.deepcopy(best)
                del candidate['operations'][begin:begin+width]
                if not candidate['operations']: continue
                if reproduces(candidate):
                    best = candidate; pieces = max(2, pieces - 1); reduced = True; save(best); break
                save(best)
            if not reduced:
                if pieces >= len(best['operations']): break
                pieces = min(len(best['operations']), pieces * 2)
        save(best, finished=True)
    print('Retained', len(best['operations']), 'of', len(trace['operations']), 'operations;', len(records), 'replays')

if __name__ == '__main__': main()
