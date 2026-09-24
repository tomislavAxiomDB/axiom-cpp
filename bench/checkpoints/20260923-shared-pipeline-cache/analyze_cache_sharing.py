#!/usr/bin/env python3
"""Describe sampled cache duty/turnover; no DB access or causal speedup claim."""
import argparse
import csv
import datetime
import json
import pathlib
import re


def point_read_metrics(read_amp, calls):
    """Scan-only E has no point-read denominator; F counts all of its Gets."""
    reads = calls.get('READ', 0)
    return dict(total_read_calls=reads,
                memtable_hit_fraction=(1 - int(read_amp['gets']) / reads) if reads else None,
                physical_pages_per_read=(int(read_amp['page_reads']) / reads) if reads else None)


def analyze(root):
    start = None
    runtime = None
    cache = read_amp = None
    in_run = False
    with (root / 'run.log').open() as stream:
        for line in stream:
            if line.startswith('Run threads:'):
                in_run = True
            if in_run and start is None and (m := re.match(
                    r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) 0 sec:', line)):
                start = datetime.datetime.strptime(m[1], '%Y-%m-%d %H:%M:%S').replace(
                    tzinfo=datetime.timezone.utc).timestamp() * 1000
            if line.startswith('Run runtime(sec):'):
                runtime = float(line.split(':', 1)[1])
            if line.startswith('[axiom-cache] phase=foreground '):
                cache = dict(re.findall(r'(\w+)=([^\s]+)', line))
            if line.startswith('[axiom-read-amp] '):
                read_amp = dict(re.findall(r'(\w+)=([^\s]+)', line))
    if start is None:
        raise ValueError('workload has not started')
    end = start + runtime * 1000 if runtime else float('inf')
    with (root / 'memory-samples.tsv').open() as stream:
        rows = [r for r in csv.DictReader(stream, delimiter='\t')
                if None not in r and start <= int(r['unix_ms']) <= end]
    if len(rows) < 2:
        raise ValueError('insufficient workload memory samples')
    seconds = loan_area = mem_area = zero_seconds = below64_seconds = 0
    observed_shrink = shrink_with_reclaim = 0
    for a, b in zip(rows, rows[1:]):
        dt = (int(b['unix_ms']) - int(a['unix_ms'])) / 1000
        if dt <= 0:
            raise ValueError('nonmonotonic sample time')
        loan = int(a['cache_pipeline_reserved_now'])
        seconds += dt
        loan_area += loan * dt
        mem_area += int(a['memtable_reserved_now']) * dt
        zero_seconds += dt * (loan == 0)
        below64_seconds += dt * (loan < 64 * 2**20)
        reduction = max(0, loan - int(b['cache_pipeline_reserved_now']))
        observed_shrink += reduction
        if int(b['cache_pipeline_reclaims']) > int(a['cache_pipeline_reclaims']):
            shrink_with_reclaim += reduction
    out = dict(root=str(root), complete=runtime is not None, samples=len(rows),
               sampled_workload_seconds=seconds,
               weighted_loan_MiB=loan_area / seconds / 2**20,
               weighted_memtable_reservation_MiB=mem_area / seconds / 2**20,
               zero_loan_percent=zero_seconds / seconds * 100,
               below64MiB_loan_percent=below64_seconds / seconds * 100,
               observed_net_shrink_MiB=observed_shrink / 2**20,
               observed_shrink_in_intervals_with_write_reclaims_MiB=shrink_with_reclaim / 2**20,
               foreground_cache=cache, read_amp=read_amp,
               caveats=['Sample-held time weighting, not continuous cache instrumentation.',
                        'Net sampled decreases omit grow/shrink activity within an interval.',
                        'A write-reclaim counter change can coexist with sampler shrink; interval correlation is not exact attribution.',
                        'Capacity is charged payload plus slab metadata, not resident useful pages.',
                        'Phase boundary uses the second-resolution zero heartbeat.'])
    summary_path = root / 'summary.json'
    if read_amp and summary_path.exists():
        summary = json.loads(summary_path.read_text())
        out.update(point_read_metrics(read_amp, summary['workload_calls']))
    if cache:
        hits, misses = int(cache['hits']), int(cache['misses'])
        out['page_cache_hit_fraction'] = hits / (hits + misses) if hits + misses else 0
        out['elastic_lifetime_growth_MiB'] = int(cache['elastic_grows']) * 1060864 / 2**20
        out['elastic_foreground_shrink_MiB'] = int(cache['elastic_shrinks']) * 1060864 / 2**20
    return out


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    p.add_argument('--output', type=pathlib.Path)
    a = p.parse_args()
    encoded = json.dumps(analyze(a.root.resolve()), indent=2) + '\n'
    if a.output:
        with a.output.open('x') as stream:
            stream.write(encoded)
    else:
        print(encoded, end='')
