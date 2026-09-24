#!/usr/bin/env python3
"""Partial mixed-workload evidence; never presents a partial run as final."""
import argparse
import datetime
import json
import pathlib
import re

import scan_window

BEAT = re.compile(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;')


def heartbeat_summary(lines, max_seconds=None, max_estimated_ops=None, before_unix_us=None):
    running, chosen, started, claims = False, None, None, 0
    for line in lines:
        if line.startswith('Run threads:'):
            if running:
                raise ValueError('multiple workload phases')
            running = True
        if not running:
            continue
        if line.startswith('Run runtime(sec):'):
            break
        claims += int('[scan-fold-policy] source-tier=' in line)
        match = BEAT.match(line)
        if not match:
            continue
        stamp = int(datetime.datetime.strptime(match[1], '%Y-%m-%d %H:%M:%S').replace(
            tzinfo=datetime.timezone.utc).timestamp() * 1e6)
        seconds, calls = int(match[2]), int(match[3])
        estimated = calls * 10 // 11
        if seconds == 0:
            if started is not None:
                raise ValueError('duplicate workload start')
            started = stamp
            continue
        if ((max_seconds is not None and seconds > max_seconds) or
            (max_estimated_ops is not None and estimated > max_estimated_ops) or
            (before_unix_us is not None and stamp >= before_unix_us)):
            break
        blocks = re.findall(r'\[([A-Z_-]+): Count=(\d+)([^\]]*)\]', line)
        counts = {name: int(count) for name, count, _ in blocks}
        if (sum(counts.values()) != calls or len(counts) != len(blocks) or
            any(n for k, n in counts.items() if k.endswith(('-FAILED', '_FAILED')))):
            raise ValueError('failed or inconsistent heartbeat')
        if {k for k, v in counts.items() if v} != {'READ', 'UPDATE', 'INSERT', 'SCAN'}:
            raise ValueError('not the mixed workload')
        latency = {name: {key: float(value) for key, value in
                   re.findall(r'([\d.]+|Avg|Min|Max)=([\d.]+)', tail)}
                   for name, _, tail in blocks}
        chosen = dict(start_unix_us=started, end_unix_us=stamp, elapsed_seconds=seconds,
            estimated_transactions=estimated, estimated_transactions_per_second=estimated / seconds,
            engine_calls=counts, optional_claims_before_heartbeat=claims,
            cumulative_call_latency_us=latency,
            caveat='Partial heartbeat only; logical count uses engine calls *10/11. '
                   'Latencies are per engine call, not combined client RMW. No final result or cleanup claim.')
    if chosen is None or started is None:
        raise ValueError('no complete mixed-workload interval')
    return chosen


def analyze(root, **limits):
    status = dict(line.split('=', 1) for line in (root / 'tracked-service.status').read_text().splitlines()
                  if '=' in line)
    if status.get('workload_letter') != 'M1':
        raise ValueError('not an M1 run')
    with (root / 'run.log').open() as stream:
        result = heartbeat_summary(stream, **limits)
    result.update(root=str(root), native_state=status.get('state'))
    result['scan_interval'] = scan_window.analyze(root / 'routing-samples.tsv.scans.tsv',
        (result['end_unix_us'] - result['start_unix_us']) / 1e6, result['end_unix_us'],
        starting_us=result['start_unix_us'])
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--max-seconds', type=int)
    parser.add_argument('--max-estimated-ops', type=int)
    parser.add_argument('--before-unix-us', type=int,
                        help='exclude heartbeats at/after a stop request or other boundary')
    args = parser.parse_args()
    print(json.dumps(analyze(args.root.resolve(), max_seconds=args.max_seconds,
        max_estimated_ops=args.max_estimated_ops, before_unix_us=args.before_unix_us),
        indent=2, allow_nan=False))
