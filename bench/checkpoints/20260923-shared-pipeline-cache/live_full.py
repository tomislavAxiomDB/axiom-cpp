#!/usr/bin/env python3
"""Small read-only progress view; no database access or benchmark mutation."""
import json
import pathlib
import subprocess
import sys

root = pathlib.Path(sys.argv[1]).resolve()
p = json.loads(subprocess.check_output(['python3', '-B', str(root / 'progress.py')], text=True))
out = dict(utc=p['utc'], state=p['state'], pid=p['ycsb_pid'])
if 'progress' in p:
    b = p['progress']
    out.update(phase=b['kind'], operations=b['operations'], elapsed_s=b['seconds'],
               estimated_transactions=b.get('estimated_transactions', False),
               cumulative_Mops=b.get('cumulative_ops_s', 0) / 1e6,
               recent_Mops=b.get('recent_ops_s', 0) / 1e6,
               recent_s=b.get('recent_seconds'))
if 'resources_recent' in p:
    r = p['resources_recent']
    out.update(cpu_cores=r['process_cpu_cores'], rss_GiB=r['rss_GiB'],
               read_MiB_s=r['read_MiB_s'], write_MiB_s=r['write_MiB_s'])
mem = root / 'memory-samples.tsv'
if mem.exists():
    with mem.open('rb') as stream:
        header = stream.readline().decode().rstrip().split('\t')
        stream.seek(max(0, mem.stat().st_size - 32768))
        lines = stream.read().decode().splitlines()
    rows = [dict(zip(header, line.split('\t'))) for line in lines
            if len(line.split('\t')) == len(header) and line.split('\t')[0].isdigit()]
    if rows:
        row = rows[-1]
        out.update(loan_MiB=int(row['cache_pipeline_reserved_now']) / 2**20,
                   loan_peak_MiB=int(row['cache_pipeline_reserved_peak']) / 2**20,
                   memtable_reserved_MiB=int(row['memtable_reserved_now']) / 2**20,
                   write_reclaims=int(row['cache_pipeline_reclaims']),
                   reclaim_s=int(row['cache_pipeline_reclaim_ns']) / 1e9,
                   HWM_GiB=int(row['vmhwm_kib']) / 2**20)
if p.get('phase_metrics_in_tail'):
    out['final_metrics'] = p['phase_metrics_in_tail']
print(json.dumps(out, separators=(',', ':')))
