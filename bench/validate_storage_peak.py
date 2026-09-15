#!/usr/bin/env python3
"""Validate exact Axiom pool peak accounting from a completed run's footer.

Read-only: never opens a database or backing device. Ordinary benchmark
correctness/count validation remains mandatory and separate.
"""
import argparse
import io
import json
import re
from pathlib import Path


def read_peak(lines):
    records = []
    for line in lines:
        if not line.startswith('[axiom-storage] phase=settled '):
            continue
        pairs = [word.split('=', 1) for word in line.split()[1:]]
        fields = dict(pairs)
        if len(fields) != len(pairs):
            raise ValueError('duplicate storage field')
        records.append(fields)
    if len(records) != 1:
        raise ValueError('expected exactly one settled pool footer')
    fields = records[0]
    names = ('capacity_bytes', 'usable_bytes', 'allocated_bytes',
             'peak_allocated_bytes', 'reserved_bytes', 'peak_occupied_bytes',
             'retired_pinned_bytes', 'logical_bytes')
    if any(not re.fullmatch(r'[0-9]+', fields.get(k, '')) for k in names):
        raise ValueError('missing or non-integer byte accounting')
    result = {k: int(fields[k]) for k in names}
    c, u, a, p, r, total, retired, logical = (result[k] for k in names)
    if not (0 < u <= c and 0 <= a <= p <= u and r == c - u
            and total == p + r and retired <= a and logical <= a
            and all(n % (1 << 20) == 0 for n in (u, a, p, retired))):
        raise ValueError('inconsistent pool accounting')
    if fields.get('peak_scope') != 'mount_lifetime':
        raise ValueError('missing exact peak scope')
    result.update(peak_scope='mount_lifetime', measurement='allocation_events',
                  peak_occupied_GiB=total / 2**30,
                  peak_occupied_TiB=total / 2**40,
                  settled_occupied_GiB=(a + r) / 2**30,
                  peak_fraction_of_capacity=total / c)
    return result


def self_test():
    fields = dict(phase='settled', capacity_bytes=128 << 20,
                  usable_bytes=119 << 20, allocated_bytes=2 << 20,
                  peak_allocated_bytes=16 << 20, reserved_bytes=9 << 20,
                  peak_occupied_bytes=25 << 20, retired_pinned_bytes=0,
                  logical_bytes=1, peak_scope='mount_lifetime')
    def line(values):
        return '[axiom-storage] ' + ' '.join(f'{k}={v}' for k, v in values.items()) + '\n'
    good = line(fields)
    assert read_peak(io.StringIO(good))['peak_occupied_bytes'] == 25 << 20
    bad = ['', good + good, good.replace(' peak_scope=mount_lifetime', ''),
           good.rstrip() + ' allocated_bytes=0\n']
    for name in fields:
        if name != 'phase':
            bad.append(line(dict(fields, **{name: 'invalid'})))
    for key, value in [('peak_allocated_bytes', 1 << 20),
                       ('peak_allocated_bytes', 120 << 20),
                       ('peak_occupied_bytes', 24 << 20),
                       ('retired_pinned_bytes', 3 << 20),
                       ('reserved_bytes', 8 << 20)]:
        bad.append(line(dict(fields, **{key: value})))
    for fixture in bad:
        try:
            read_peak(io.StringIO(fixture))
        except ValueError:
            continue
        raise AssertionError('invalid peak fixture accepted')
    print('PASS exact peak-footer validation and negative fixtures')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', nargs='?', type=Path)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
    elif args.log:
        with args.log.open() as stream:
            print(json.dumps(read_peak(stream), indent=2))
    else:
        parser.error('provide a completed run.log or --self-test')
