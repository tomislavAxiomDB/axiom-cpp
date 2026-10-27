#!/usr/bin/env python3
from pathlib import Path
import json,os
p=Path(__file__).resolve().parent/'rocks-durable-tx'
def tail(path,limit):
 if not path.exists(): return []
 with path.open('rb') as f:
  f.seek(0,2);f.seek(max(0,f.tell()-limit));lines=f.read().splitlines()
 out=[]
 for line in lines:
  try:out.append(json.loads(line))
  except ValueError:pass
 return out
state=json.loads((p/'run-status.json').read_text())
result={'run':state}
events=tail(p/'diagnostic.jsonl',3000000)
progress=[x for x in events if x.get('event')=='progress']
samples=[x for x in events if x.get('event')=='mixed-sample']
if samples:
 with (p/'diagnostic.jsonl').open() as source:
  begin=next(x for line in source if (x:=json.loads(line)).get('event')=='mixed-begin')
 a,b=samples[max(0,len(samples)-31)],samples[-1]
 i=0 if b['monotonic_ns']<begin['warmup_end_monotonic_ns'] else 1
 start=begin['begin_monotonic_ns'] if i==0 else begin['warmup_end_monotonic_ns']
 if i==1 and a['monotonic_ns']<start: a=next(x for x in samples if x['monotonic_ns']>=start)
 elapsed=(b['monotonic_ns']-start)/1e9
 count=sum(x['committed'] for x in b['stages'][i].values())
 delta=(b['monotonic_ns']-a['monotonic_ns'])/1e9
 result['progress']={'phase':'warmup' if i==0 else 'measurement','seconds':elapsed,'committed':count,'cumulative_committed_s':count/elapsed if elapsed else None,'recent_committed_s':(count-sum(x['committed'] for x in a['stages'][i].values()))/delta if delta else None}
elif progress:
 a,b=progress[max(0,len(progress)-7)],progress[-1]
 result['progress']={k:v for k,v in b.items() if k in ['phase','seconds','completed','keys']}
 result['progress']['cumulative_ops_s']=b['completed']/b['seconds']
 if b['seconds']>a['seconds']:result['progress']['recent_ops_s']=(b['completed']-a['completed'])/(b['seconds']-a['seconds'])
rs=tail(p/'resources.jsonl',300000)
if len(rs)>1:
 a,b=rs[max(0,len(rs)-31)],rs[-1];dt=(b['monotonic_ns']-a['monotonic_ns'])/1e9;d=[y-x for x,y in zip(a['device_stat'],b['device_stat'])]
 result['resources']={'utc':b['utc'],'cpu_cores':(b['cpu_ticks']-a['cpu_ticks'])/os.sysconf('SC_CLK_TCK')/dt,'read_GBs':d[2]*512/1e9/dt,'write_GBs':d[6]*512/1e9/dt,'device_busy_pct':d[9]/10/dt,'filesystem_free_GiB':b['filesystem_free_bytes']/2**30,'memory':[s for s in b['status'].splitlines() if s.startswith(('VmRSS:','VmHWM:','Threads:'))]}
if (p/'summary.json').exists():
 s=json.loads((p/'summary.json').read_text());result['summary']={k:s[k] for k in ['state','committed_s','peak_rss_kib']}
print(json.dumps(result,indent=2))
