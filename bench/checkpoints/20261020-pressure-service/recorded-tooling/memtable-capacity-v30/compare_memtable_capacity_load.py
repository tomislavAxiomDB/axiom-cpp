#!/usr/bin/env python3
"""Compare existing equal-record load samples; no engine probes or new runs."""
import collections
import json
from pathlib import Path
import sys
from compare_geometric_load import snapshot

R=Path(__file__).resolve().parent
target=int(sys.argv[1])
result={'target_records':target,'runs':{},'limits':[
    'Load cutoff is interpolated from ten-second progress reports and uses nearest resource sample.',
    'Thread CPU is the greatest sampled lifetime CPU per tid before cutoff; one-second sampling misses short threads and final CPU tails.',
    'The ycsb worker group includes client and unnamed engine/observer threads.',
    'Partial-load measurements do not establish full A/E/TX acceptance.'
]}
paths={'memtable_capacity_v30':R/'ycsb-memtable-capacity-v30/a5b',
       'partition_result_alignment_v29':R/'ycsb-partition-result-alignment-v29/a5b',
       'independent_pacing_v28':R/'ycsb-independent-pacing-v28/a5b',
       'buffer_reuse_v27':R/'ycsb-compaction-buffer-reuse-v27/a5b',
       'slices_pacing_v26':R/'ycsb-record-slices-v26/a5b',
       'caller_v25':R/'ycsb-caller-measurement-v25/a5b',
       'geometric_v24':R/'ycsb-geometric-size-v24/a5b',
       'september':R/'september-control/a5b'}
for name,packet in paths.items():
    saved=R/f'partition-result-alignment-v29-load-at-{target}.json'
    if name!='memtable_capacity_v30' and saved.exists():
        result['runs'][name]=json.loads(saved.read_text())['runs'][name]
        continue
    summary=snapshot(packet,target)
    if summary['state']=='REACHED':
        threads={}
        for line in (packet/'resources.jsonl').open():
            try:row=json.loads(line)
            except json.JSONDecodeError:continue
            if row['utc']>summary['resource_sample_utc']:break
            for t in row['threads']:
                cpu=int(t['schedstat'].split()[0])/1e9
                if t['tid'] not in threads or cpu>threads[t['tid']][1]:
                    threads[t['tid']]=(t['name'],cpu)
        groups=collections.defaultdict(float)
        for worker,cpu in threads.values():groups[worker]+=cpu
        summary['sampled_cpu_seconds_by_worker']=dict(groups)
        summary['sampled_thread_cpu_seconds']=sum(groups.values())
    result['runs'][name]=summary
for dest in [R,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
             Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]:
    (dest/f'memtable-capacity-v30-load-at-{target}.json').write_text(json.dumps(result,indent=2)+'\n')
for name,d in result['runs'].items():
    print(name,json.dumps({k:d[k] for k in ['state','seconds_approx','ops_s_approx',
        'total_bytes_sampled','cpu_seconds_sampled','sampled_cpu_seconds_by_worker'] if k in d}))
