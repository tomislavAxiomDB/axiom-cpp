#!/usr/bin/env python3
"""Report the point-write candidate against the existing v4 controls.
Usage: compare.py <completed candidate run directory>
"""
import csv
import json
import re
import sys

csv.field_size_limit(1 << 30)
runs = [('point-writes', sys.argv[1]),
        ('v4 clr6tdyu', '/home/ubuntu/axiom-payback-run.20261003.clr6tdyu/growth.growth-clr6tdyu/runs/axiom-on-growth-clr6tdyu'),
        ('v4 rep vdpeyybi', '/home/ubuntu/axiom-payback-repeat.20261003.vdpeyybi/growth.growth-vdpeyybi/runs/axiom-on-growth-vdpeyybi')]
names = ['100k', '200k', '350k', '500k', 'r350k', 'r200k']
S = {n: json.load(open(p + '/summary.json')) for n, p in runs}

print('load/s, RSS, totals:')
for n, _ in runs:
    d = S[n]; w = d['whole_process_resources']
    rej = sum(p['rejected'] for p in d['phases']); comp = sum(p['completed'] for p in d['phases'])
    print(f"  {n:16} load {d['load_inserts_s']/1e6:.3f}M/s  rss {w['Maximum resident set size (kbytes)']/2**20:.2f} GiB"
          f"  completed {comp/1e6:.1f}M rejected {rej/1e6:.1f}M  hash {d['complete']['offered_stream_hash']} valid {d['validation']}")
for metric in ('mean', 'p99', 'p999'):
    print(f'\nGet {metric} (ms) by phase')
    print('  ' + ' ' * 16 + ''.join(f'{x:>9}' for x in names))
    for n, _ in runs:
        ph = S[n]['phases']
        print('  ' + f'{n:16}' + ''.join(f"{ph[i]['offered_metrics']['READ']['response'][metric+'_us']/1e3:9.2f}" for i in range(6)))
print('\nrejection % by phase')
for n, _ in runs:
    ph = S[n]['phases']
    print('  ' + f'{n:16}' + ''.join(f"{ph[i]['rejection_fraction']*100:9.3f}" for i in range(6)))


def routing(path, epoch_ms):
    """bits per physical route entry (without / with fences): end of load, then
    mean and max over each 1200 s phase; exact samples only."""
    rows = []
    with open(path + '/routing-samples.tsv') as f:
        for r in csv.DictReader(f, delimiter='\t'):
            if r.get('exact') != '1' or not r.get('entries') or int(r['entries']) == 0:
                continue
            rows.append((int(r['unix_ms']), int(r['entries']),
                         float(r['bpe_without_fences']), float(r['bpe_with_fences'])))
    load = [x for x in rows if x[0] < epoch_ms]
    out = dict(load_end=load[-1] if load else None, phases=[])
    for i in range(6):
        lo, hi = epoch_ms + i * 1200000, epoch_ms + (i + 1) * 1200000
        win = [x for x in rows if lo <= x[0] < hi]
        out['phases'].append(None if not win else dict(
            entries=win[-1][1], mean=sum(x[2] for x in win) / len(win), max=max(x[2] for x in win),
            mean_f=sum(x[3] for x in win) / len(win)))
    return out


print('\nrouting bits per physical entry, no fences (end of load | per-phase mean)')
print('  ' + ' ' * 16 + f"{'load':>9}" + ''.join(f'{x:>9}' for x in names))
R = {}
for n, p in runs:
    R[n] = routing(p, S[n]['epoch']['unix_us'] // 1000)
    le = R[n]['load_end']
    print('  ' + f'{n:16}' + (f'{le[2]:9.2f}' if le else f"{'-':>9}") +
          ''.join(f"{q['mean']:9.2f}" if q else f"{'-':>9}" for q in R[n]['phases']))
print('\nrouting bits per physical entry, no fences (per-phase max)')
for n, _ in runs:
    print('  ' + f'{n:16}' + ' ' * 9 + ''.join(f"{q['max']:9.2f}" if q else f"{'-':>9}" for q in R[n]['phases']))
print('\nrouting bits per physical entry WITH fences (end of load | per-phase mean)')
for n, _ in runs:
    le = R[n]['load_end']
    print('  ' + f'{n:16}' + (f'{le[3]:9.2f}' if le else f"{'-':>9}") +
          ''.join(f"{q['mean_f']:9.2f}" if q else f"{'-':>9}" for q in R[n]['phases']))
print('\nphysical route entries at end of each phase (M)')
for n, _ in runs:
    print('  ' + f'{n:16}' + ' ' * 9 + ''.join(f"{q['entries']/1e6:9.0f}" if q else f"{'-':>9}" for q in R[n]['phases']))

print('\nread amplification (whole run, final [axiom-read-amp])')
for n, p in runs:
    lines = [l for l in open(p + '/run.log', errors='replace') if l.startswith('[axiom-read-amp]')]
    if not lines:
        print(f'  {n:16} -'); continue
    kv = dict(re.findall(r'(\w+)=([0-9.]+)', lines[-1]))
    gets = float(kv['gets'])
    print(f"  {n:16} gets {gets/1e9:.3f}B  probes/get {kv['probes_per_get']}  false-positive probes/get "
          f"{float(kv['probe_fp'])/gets:.5f}  stale {kv['probe_stale']}  pages/get {kv['pages_per_get']}")

print('\nwhole-run device writes (first to last process-I/O sample; no other device user):')
for n, p in runs:
    first = last = None
    with open(p + '/cpu-io-samples.tsv') as stream:
        rows = csv.DictReader((line for line in stream if not line.startswith('#')), delimiter='\t')
        for row in rows:
            if first is None:
                first = row
            last = row
    if first is None or last is None:
        print(f'  {n:16} unavailable')
        continue
    written = (int(last['dev_write_sectors']) - int(first['dev_write_sectors'])) * 512
    print(f'  {n:16} {written} bytes ({written / 2**40:.3f} TiB)')

candidate = S['point-writes']
controls = [S[n] for n, _ in runs if n != 'point-writes']
load_floor = min(row['load_inserts_s'] for row in controls) * 0.97
rss_ceiling = max(row['whole_process_resources']['Maximum resident set size (kbytes)']
                  for row in controls) * 1.03
reject_ceiling = max(sum(p['rejected'] for p in row['phases']) for row in controls) * 1.01
checks = {
    'load_at_least_slowest_control_minus_3_percent': candidate['load_inserts_s'] >= load_floor,
    'rss_at_most_largest_control_plus_3_percent':
        candidate['whole_process_resources']['Maximum resident set size (kbytes)'] <= rss_ceiling,
    'rejections_at_most_largest_control_plus_1_percent':
        sum(p['rejected'] for p in candidate['phases']) <= reject_ceiling,
}
print('\nselected numerical guardrails:')
print(json.dumps(dict(checks=checks, load_floor=load_floor, rss_ceiling_kib=rss_ceiling,
                     reject_ceiling=reject_ceiling), indent=2))
print('This report does not accept M3: atomic batches/ranges, feature workloads and the agreed '
      'Get-latency tolerance remain outstanding; device-write growth requires author review.')
