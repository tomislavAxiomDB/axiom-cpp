#!/usr/bin/env python3
"""Sampled cache transition observations; never infer per-request stall latency."""
import argparse
import csv
import json
import pathlib

FULL_LOAN = 636518400  # Observed full-loan target for this 608MiB configuration.


def window(rows, begin, end):
    before = [r for r in rows if r['unix_us'] < begin]
    inside = [r for r in rows if begin <= r['unix_us'] < end]
    if not before or not inside:
        raise ValueError('missing boundary/interior samples')
    a, b = before[-1], inside[-1]
    full = next((r for r in inside if r['loan_bytes'] >= FULL_LOAN), None)
    return dict(sample_count=len(inside),
        begin_preceding_sample_gap_us=begin-a['unix_us'],
        end_preceding_sample_gap_us=end-b['unix_us'],
        first_inside_sample_gap_us=inside[0]['unix_us']-begin,
        sampled_min_loan_bytes=min(r['loan_bytes'] for r in inside),
        sampled_max_loan_bytes=max(r['loan_bytes'] for r in inside),
        first_full_loan_seconds=(full['unix_us']-begin)/1e6 if full else None,
        preceding_sample_reclaim_count_delta=b['reclaims']-a['reclaims'],
        preceding_sample_reclaim_ns_delta=b['reclaim_ns']-a['reclaim_ns'])


def analyze(root):
    metrics = json.loads((root / 'summary.json').read_text())
    if metrics['validation'] != 'PASS' or metrics['config']['recordcount'] != 5000000000:
        raise ValueError('requires validated 5B result')
    rows = []
    with (root / 'memory-samples.tsv').open() as f:
        for r in csv.DictReader(f, delimiter='\t'):
            rows.append(dict(unix_us=int(r['unix_ms'])*1000,
                loan_bytes=int(r['cache_pipeline_reserved_now']),
                reclaims=int(r['cache_pipeline_reclaims']),
                reclaim_ns=int(r['cache_pipeline_reclaim_ns'])))
    if any(b['unix_us'] < a['unix_us'] for a, b in zip(rows, rows[1:])):
        raise ValueError('nonmonotonic wall-clock samples')
    epoch = metrics['epoch']['unix_us']
    phases = [dict(slot=p['slot'], name=p['name'], seconds=(p['end_us']-p['begin_us'])/1e6,
                   **window(rows, epoch+p['begin_us'], epoch+p['end_us']))
              for p in metrics['config']['schedule']]
    return dict(root=str(root), full_loan_reference_bytes=FULL_LOAN, phases=phases,
        caveat='Sampled loan observations, not exact transition timestamps. Counter deltas use '
               'the last samples before each boundary; gaps are reported. Outstanding operations '
               'can cross phase boundaries. Reclaim time is aggregated, not request latency. '
               'Read recovery also reflects normal memtables, locality and background work.')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    p.add_argument('--output', type=pathlib.Path)
    args = p.parse_args()
    result = json.dumps(analyze(args.root.resolve()), indent=2) + '\n'
    if args.output:
        with args.output.open('x') as out:
            out.write(result)
    print(result, end='')
