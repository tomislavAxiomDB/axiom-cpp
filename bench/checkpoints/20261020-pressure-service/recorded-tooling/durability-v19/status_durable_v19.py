#!/usr/bin/env python3
import json
import os
import pathlib
import sys

p = pathlib.Path(__file__).resolve().parent / 'relational-durable-v19'
def rows(path, size):
    with path.open('rb') as f:
        f.seek(0, 2); f.seek(max(0, f.tell() - size)); lines = f.read().splitlines()
    result = []
    for line in lines:
        try: result.append(json.loads(line))
        except ValueError: pass
    return result

events = rows(p / 'diagnostic.jsonl', 3000000)
samples = [r for r in events if r.get('event') == 'mixed-sample']
output = {'run': json.loads((p / 'run-status.json').read_text()),
          'last_events': [{k:v for k,v in r.items() if k not in ('resources', 'stages', 'by_type', 'caller_attempts', 'latency_committed', 'latency_attempts', 'read_service')}
                          for r in events[-2:]]}
if samples:
    a, b = samples[max(0,len(samples)-31)], samples[-1]
    with (p / 'diagnostic.jsonl').open() as source:
        begin = next(r for line in source if (r := json.loads(line)).get('event') == 'mixed-begin')
    dt = (b['monotonic_ns'] - a['monotonic_ns']) / 1e9
    output['recent_mixed'] = {'seconds': dt, 'stages': []}
    for i in range(2):
        totals = {k: sum(x[k] for x in b['stages'][i].values()) for k in ('attempts','committed')}
        start = begin['begin_monotonic_ns'] if i == 0 else begin['warmup_end_monotonic_ns']
        end = min(b['monotonic_ns'], begin['warmup_end_monotonic_ns'] if i == 0 else begin['measurement_end_monotonic_ns'])
        totals['elapsed_seconds'] = max(0, (end - start) / 1e9)
        totals['cumulative_committed_s'] = totals['committed'] / totals['elapsed_seconds'] if totals['elapsed_seconds'] else None
        totals['recent_committed_s'] = (totals['committed'] - sum(x['committed'] for x in a['stages'][i].values())) / dt if dt else None
        output['recent_mixed']['stages'].append(totals)
    output['read_service'] = b.get('read_service')
    if dt and 'wal' in a.get('read_service', {}) and 'wal' in b.get('read_service', {}):
        wa, wb = a['read_service']['wal'], b['read_service']['wal']
        output['recent_wal'] = {k + '_s': (wb[k] - wa[k]) / dt for k in
                                ('requests', 'completions', 'enqueued_cells', 'durable_cells', 'submitted_blocks', 'completed_blocks')}
rr = rows(p / 'resources.jsonl', 6000000)
if len(rr) > 1:
    a, b = rr[max(0,len(rr)-31)], rr[-1]
    dt = (b['monotonic_ns'] - a['monotonic_ns']) / 1e9
    d = [y-x for x,y in zip(a['device_stat'], b['device_stat'])]
    output['resource_interval'] = {'utc': b['utc'], 'seconds': dt,
        'cpu_cores': (b['cpu_ticks']-a['cpu_ticks']) / os.sysconf('SC_CLK_TCK') / dt,
        'read_GBs': d[2] * 512 / 1e9 / dt, 'write_GBs': d[6] * 512 / 1e9 / dt,
        'device_busy_pct': d[9] / 10 / dt,
        'sampled_inflight_mean': sum(x['device_stat'][8] for x in rr[-30:]) / len(rr[-30:]),
        'weighted_queue_mean': d[10] / 1000 / dt if 0 <= d[10] < dt * 1000 * 10000 else None,
        'memory': [s for s in b['status'].splitlines() if s.startswith(('VmRSS:', 'VmHWM:', 'Threads:'))]}
    old = {t['tid']:t for t in a['threads']}
    tt = [{'name':t['name'], 'tid':t['tid'], 'cpu_cores':(t['cpu_ticks'] - old.get(t['tid'],t)['cpu_ticks']) / 100 / dt,
           'wchan':t['wchan']} for t in b['threads']]
    output['resource_interval']['top_threads'] = sorted(tt,key=lambda t:-t['cpu_cores'])[:8]
if '--brief' in sys.argv:
    resource = output.get('resource_interval', {})
    brief = {'state': output['run']['state'], 'utc': resource.get('utc'),
             'stages': output.get('recent_mixed', {}).get('stages'),
             'resources': {k:v for k,v in resource.items() if k not in ('top_threads','utc')},
             'wal': output.get('read_service', {}).get('wal')}
    print(json.dumps(brief, indent=2))
else:
    print(json.dumps(output, indent=2))
