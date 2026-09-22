#!/usr/bin/env python3
"""Read-only load-window evidence; fixed reported intervals, not stall attribution."""
import argparse
import json
import pathlib
import re

HEARTBEAT = re.compile(r'^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d ([0-9.]+) sec: (\d+) operations;')


def analyze(root):
    beats, transitions = [], []
    with (root / 'run.log').open() as stream:
        for line in stream:
            if line.startswith('Run threads:'):
                break
            found = HEARTBEAT.match(line)
            if found:
                beat = (float(found[1]), int(found[2]))
                if not beats or beat[0] > beats[-1][0]:
                    beats.append(beat)
            if '[tiering] rolling-bottom-deepen ' in line or '[tiering] geometric-regrade ' in line:
                transitions.append(line.strip())
    windows = [dict(start_s=a[0], end_s=b[0], seconds=b[0] - a[0],
                    start_records=a[1], end_records=b[1],
                    ops_s=(b[1] - a[1]) / (b[0] - a[0]))
               for a, b in zip(beats, beats[1:])]
    thresholds = {}
    for threshold in (100000, 500000, 1000000):
        total = longest = consecutive = 0
        count = 0
        for window in windows:
            if window['ops_s'] < threshold:
                count += 1
                total += window['seconds']
                consecutive += window['seconds']
                longest = max(longest, consecutive)
            else:
                consecutive = 0
        thresholds[str(threshold)] = dict(intervals=count, seconds=total,
                                          longest_consecutive_seconds=longest)
    return dict(root=str(root), last_heartbeat=beats[-1] if beats else None,
                measured_seconds=sum(w['seconds'] for w in windows),
                intervals=len(windows), below_ops_s=thresholds,
                slowest=sorted(windows, key=lambda w: w['ops_s'])[:12],
                transitions=transitions,
                caveat='Heartbeat intervals are normally 10s; gaps/final partial intervals retain '
                       'their actual lengths. This measures low foreground throughput, not why '
                       'it occurred. A running prefix is not a full-run comparison.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', type=pathlib.Path, nargs='+')
    args = parser.parse_args()
    print(json.dumps([analyze(root) for root in args.roots], indent=2))
