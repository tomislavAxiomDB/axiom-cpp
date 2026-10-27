#!/usr/bin/env python3
"""Attribute archived load CPU by sampled worker name; never touch the engine."""
import collections
import json
import os
from pathlib import Path

R = Path(__file__).resolve().parent
cutoffs = json.loads((R/'geometric-v24-load-at-5000000000.json').read_text())['runs']
result = {'runs': {}, 'limitations': [
    'One-second thread samples miss threads that start and exit between samples and their final CPU tail.',
    'Each thread contributes its largest observed cumulative counter before the recorded load cutoff.',
    'The ycsb thread name includes unnamed engine and client threads; it is not a foreground attribution.',
    'Scheduler waiting is runnable-but-unscheduled time, not an I/O or dependency wait.',
]}
for name, packet in [('geometric_v24', 'ycsb-geometric-size-v24/a5b'),
                     ('september_rerun', 'september-control/a5b')]:
    stop = cutoffs[name]['resource_sample_utc']
    maxima = {}
    first = last = None
    for line in (R/packet/'resources.jsonl').open():
        row = json.loads(line)
        if row['utc'] > stop:
            break
        if first is None:
            first = row
        last = row
        for thread in row['threads']:
            cpu, wait, switches = map(int, thread['schedstat'].split())
            key = thread['tid']
            before = maxima.get(key)
            if before is None or cpu >= before['cpu_ns']:
                maxima[key] = {'name':thread['name'], 'cpu_ns':cpu,
                               'runnable_wait_ns':wait, 'cpu_ticks':thread['cpu_ticks']}
    by_name = collections.defaultdict(lambda: {'threads':0, 'cpu_seconds':0., 'runnable_wait_seconds':0.})
    for thread in maxima.values():
        d = by_name[thread['name']]
        d['threads'] += 1
        d['cpu_seconds'] += thread['cpu_ns']/1e9
        d['runnable_wait_seconds'] += thread['runnable_wait_ns']/1e9
    total = (last['cpu_ticks']-first['cpu_ticks'])/os.sysconf('SC_CLK_TCK')
    attributed = sum(d['cpu_seconds'] for d in by_name.values())
    result['runs'][name] = {'cutoff_utc':stop, 'process_cpu_seconds':total,
        'sampled_thread_cpu_seconds':attributed, 'unattributed_seconds':total-attributed,
        'by_name':dict(sorted(by_name.items(), key=lambda x:-x[1]['cpu_seconds']))}
for dest in [R, Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
             Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]:
    (dest/'geometric-v24-load-cpu-by-worker.json').write_text(json.dumps(result,indent=2)+'\n')
for name,d in result['runs'].items():
    print(name, 'total',round(d['process_cpu_seconds'],2), 'unattributed',round(d['unattributed_seconds'],2))
    for worker,v in d['by_name'].items():
        print(worker, v['threads'], round(v['cpu_seconds'],2), round(v['runnable_wait_seconds'],2))
