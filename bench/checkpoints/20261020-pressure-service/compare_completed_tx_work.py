#!/usr/bin/env python3
import json
from pathlib import Path
r=Path(__file__).resolve().parent
runs={'v16-wal-off':r/'relational-v16/ready-selection','v18-sync':r/'relational-durable-v18','v20-sync':r/'relational-durable-v20'}
out={'question':'After correcting bottom sibling growth, how much excess physical work remains at equal successful transaction counts?','caveat':'Retained v16 restored a postload image, durable candidates loaded fresh. Same validated resources aside from authorized WAL/sync and recorded source fixes. Count endpoints are first 1Hz sample reaching target. Process I/O includes all engine work, not just compaction; summed I/O wait is not elapsed transaction critical path.','windows':[]}
for label,p in runs.items():
 events=[json.loads(x) for x in (p/'diagnostic.jsonl').open()]
 begin=next(x for x in events if x.get('event')=='mixed-begin')
 samples=[x for x in events if x.get('event')=='mixed-sample']
 def count(row,stage=None):
  return sum(x['committed'] for i,g in enumerate(row.get('stages',[])) for x in g.values() if stage is None or i==stage)
 def io(row,key):return row.get('process_io',row)[key]
 def at(row):return row.get('monotonic_ns',row.get('begin_monotonic_ns'))
 for window,stage,start in [('first-50M-mixed',None,begin),('first-50M-measured',1,next(x for x in samples if x['monotonic_ns']>=begin['warmup_end_monotonic_ns']))]:
  initial=count(start,stage)
  end=next(x for x in samples if count(x,stage)-initial>=50000000)
  commits=count(end,stage)-initial;seconds=(at(end)-at(start))/1e9
  row={'run':label,'window':window,'commits':commits,'seconds':seconds,'committed_s':commits/seconds}
  for k in ['read','write']:
   b=io(end,'process_'+k+'_bytes')-io(start,'process_'+k+'_bytes')
   row['process_'+k+'_GB']=b/1e9;row['process_'+k+'_bytes_per_commit']=b/commits
  sa,sb=start.get('read_service',{}),end.get('read_service',{})
  for kind in ['get','scan']:
   ops=sb[kind+'_device_ops']-sa[kind+'_device_ops'];ns=sb[kind+'_device_ns']-sa[kind+'_device_ns']
   row[kind+'_device_ops_per_commit']=ops/commits;row[kind+'_mean_device_us']=ns/ops/1000 if ops else None
  out['windows'].append(row)
(r/'bottom-young-v20/completed-equal-work-comparison.json').write_text(json.dumps(out,indent=2)+'\n')
print(json.dumps(out,indent=2))
