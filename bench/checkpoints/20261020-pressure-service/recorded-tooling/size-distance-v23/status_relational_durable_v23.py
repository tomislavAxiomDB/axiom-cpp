#!/usr/bin/env python3
import json,os,re
from pathlib import Path
R=Path(__file__).resolve().parent;P=R/'relational-durable-v23'
def read(p):return json.loads(p.read_text()) if p.exists() else None
rows=[]
if (P/'diagnostic.jsonl').exists():
 for line in (P/'diagnostic.jsonl').read_text().splitlines():
  try:rows.append(json.loads(line))
  except json.JSONDecodeError:pass
out={'run':read(P/'run-status.json')};start=next((x for x in rows if x.get('event')=='mixed-begin'),None)
samples=[x for x in rows if x.get('event')=='mixed-sample']
if start and samples:
 latest=samples[-1];stage=int(latest['monotonic_ns']>=start['warmup_end_monotonic_ns']);origin=start['warmup_end_monotonic_ns'] if stage else start['begin_monotonic_ns'];seconds=(latest['monotonic_ns']-origin)/1e9
 committed=sum(t['committed'] for t in latest['stages'][stage].values());out['progress']={'phase':'measurement' if stage else 'warmup','seconds':seconds,'committed':committed,'commits_s':committed/seconds if seconds>0 else None}
 if len(samples)>1:
  prev=samples[-2]
  if prev['monotonic_ns']>=origin:
   old=sum(t['committed'] for t in prev['stages'][stage].values());out['progress']['recent_commits_s']=(committed-old)/((latest['monotonic_ns']-prev['monotonic_ns'])/1e9)
else:
 loads=[x for x in rows if x.get('event')=='progress' and x.get('phase')=='load']
 if loads:
  latest=loads[-1];out['progress']={'phase':'load','seconds':latest['seconds'],'records':latest['keys'],'inserts_s':latest['keys']/latest['seconds']}
  if len(loads)>1:
   prev=loads[-2];out['progress']['recent_inserts_s']=(latest['keys']-prev['keys'])/(latest['seconds']-prev['seconds'])
phases=[x for x in rows if x.get('event')=='phase' and x.get('phase')=='mixed-measurement']
if phases:out['measured']={k:phases[-1][k] for k in ('seconds','committed','committed_s')};out['phase']='final validation'
complete=next((x for x in rows if x.get('event')=='complete'),None)
if complete:out['complete']=complete
f=P/'resources.jsonl';res=[]
if f.exists():
 with f.open('rb') as src:src.seek(max(0,f.stat().st_size-700000));data=src.read().decode(errors='replace')
 for line in data.splitlines():
  try:res.append(json.loads(line))
  except json.JSONDecodeError:pass
if res:
 last=res[-1];out['resource_utc']=last['utc']
 for key in ('VmRSS','VmHWM'):
  m=re.search(r'^'+key+r':\s*(\d+)',last['status'],re.M)
  if m:out[key+'_kib']=int(m.group(1))
 if len(res)>1:
  first=res[0];dt=(last['monotonic_ns']-first['monotonic_ns'])/1e9
  out['resources']={'sample_seconds':dt,'cpu_cores':(last['cpu_ticks']-first['cpu_ticks'])/os.sysconf('SC_CLK_TCK')/dt,'read_MB_s':(last['device_stat'][2]-first['device_stat'][2])*512/1e6/dt,'write_MB_s':(last['device_stat'][6]-first['device_stat'][6])*512/1e6/dt}
print(json.dumps(out))
