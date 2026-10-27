#!/usr/bin/env python3
"""Reconstruct merge inputs and lineage from existing logs, without a new run."""
import datetime,json,re
from pathlib import Path
R=Path(__file__).resolve().parent
def tier(n):return 0 if n<32 else 1+(n-32)//8
def parse(path):
 jobs=[];active={};live={};events=[];phase='load';progress=0;last_time=None;start=None;boundary=None
 for number,line in enumerate(path.open(),1):
  m=re.match(r'(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;',line)
  if m:
   stamp,seconds,progress=m.groups();progress=int(progress);last_time=int(datetime.datetime.fromisoformat(stamp+'+00:00').timestamp()*1e6)
   if start is None:start=last_time
   if boundary is None and phase=='workload':boundary=last_time
  if line.startswith('Load throughput'):phase='workload'
  for m in re.finditer(r'\[axiom-phase\] begin_unix_us=(\d+) end_unix_us=(\d+).*?phase=([^ ]+) subject=bucket-(\d+)',line):
   begin,end,kind,out=m.groups();last_time=int(end);job=active.get(int(out))
   if job is not None:
    if kind=='merge.producers.begin':job['start_us']=int(begin)
    if kind=='merge.producers.complete':job['producers_complete_us']=int(end)
    if kind=='merge-retire-delete':job['end_us']=int(end)
  m=re.search(r'\[tiering\] cooperative-plan out=bucket-(\d+).*?input-work-bytes=(\d+)',line)
  if m:
   out,work=map(int,m.groups());job={'index':len(jobs),'out':out,'out_tier':tier(out),'input_bytes':work,'plan_line':number,'plan_phase':phase,'plan_progress':progress,'approx_plan_us':last_time};jobs.append(job);active[out]=job
  m=re.search(r'route-flip sweep: bucket-(\d+) keys=(\d+)',line)
  if m and int(m[1]) in active:active[int(m[1])]['output_records']=int(m[2])
  m=re.search(r'\[tiering\] free-inputs(.*?) \(out=bucket-(\d+)\)',line)
  if m and int(m[2]) in active:
   out=int(m[2]);job=active[out];inputs=list(map(int,re.findall(r'bucket-(\d+)',m[1])));job['inputs']=inputs;job['input_tiers']=[tier(i) for i in inputs];job['input_jobs']=[live.get(i) for i in inputs];job['free_line']=number;job['completion_phase']=phase;job['completion_progress']=progress
   for i in inputs:live.pop(i,None)
   live[out]=job['index']
  if 'fold-claim ' in line or 'rolling-bottom-deepen ' in line:
   events.append({'line':number,'time_us':last_time,'phase':phase,'progress':progress,'text':line.strip()})
 for j in jobs:
  j['start_seconds']=(j.get('start_us',j['approx_plan_us'])-start)/1e6
  j['end_seconds']=(j.get('end_us',j.get('producers_complete_us',j['approx_plan_us']))-start)/1e6
  j['input_records']=[None if i is None else jobs[i].get('output_records') for i in j.get('input_jobs',[])]
 return {'log':str(path),'load_start_us':start,'workload_start_us':boundary,'jobs':jobs,'events':events}
data={name:parse(R/packet/'run.log') for name,packet in [('before','ycsb-rolling-pressure-5b/a5b'),('first_after','ycsb-size-distance-v23/a5b'),('repeat_after','ycsb-size-distance-v23-full5b/a5b')]}
for dest in (R,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')):
 (dest/'size-distance-v23-merge-lineage.json').write_text(json.dumps(data,indent=2)+'\n')
for name,d in data.items():
 print(name,'jobs',len(d['jobs']),'input_TB',sum(j['input_bytes'] for j in d['jobs'])/1e12,'load_boundary_seconds',(d['workload_start_us']-d['load_start_us'])/1e6)
 for j in d['jobs']:
  if j['out_tier']>=3:print(j['index'], 'L'+str(j['out_tier']),round(j['start_seconds'],2),round(j['end_seconds'],2),round(j['input_bytes']/1e9,3),j.get('output_records'),j.get('inputs'),j.get('input_records'))
