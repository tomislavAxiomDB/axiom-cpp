"""Compare all measured one-second intervals outside recorded merge lifecycles."""
import bisect,hashlib,json,os,re
from pathlib import Path
root=Path(__file__).resolve().parent
inputs={}
def content(p):
 b=p.read_bytes();inputs[str(p)]=hashlib.sha256(b).hexdigest();return b.decode()
def events(p):return [json.loads(s) for s in content(p).splitlines()]
def arm(p):
 state=json.loads(content(p/'run-status.json'));assert state['state']==state['permission_restore']=='PASS'
 rows=events(p/'run.jsonl');begin=next(x for x in rows if x.get('event')=='mixed-begin')
 lo=begin['warmup_end_monotonic_ns'];hi=begin['measurement_end_monotonic_ns']
 active={};spans=[];unpaired=[]
 for line in content(p/'run.stderr').splitlines():
  if not line.startswith('[axiom-phase]'):continue
  v=dict(re.findall(r'(\w+)=([^ ]+)',line));end=int(v['end_mono_us'])*1000;start=end-int(v['elapsed_us'])*1000
  if v['phase']=='merge.producers.begin':
   if v['subject'] in active:unpaired.append((v['subject'],active[v['subject']],start))
   active[v['subject']]=start
  elif v['phase']=='merge-retire-delete' and v['subject'] in active:spans.append((active.pop(v['subject']),end))
 for a,b in spans:assert b>=a
 merged=[]
 for a,b in sorted((max(lo,a),min(hi,b)) for a,b in spans if a<hi and b>lo):
  if merged and a<=merged[-1][1]:merged[-1][1]=max(b,merged[-1][1])
  else:merged.append([a,b])
 assert not any(a<hi and b>lo for _,a,b in unpaired),unpaired
 assert not any(t<hi for t in active.values()),active
 ends=[b for a,b in merged]
 def quiet(a,b):
  if a<lo or b>hi or b<=a:return False
  i=bisect.bisect_right(ends,a)
  return i==len(merged) or merged[i][0]>=b
 samples=[x for x in rows if x.get('event')=='mixed-sample'];total=lambda x:sum(y['committed'] for y in x['stages'][1].values())
 selected=[]
 for a,b in zip(samples,samples[1:]):
  if quiet(a['monotonic_ns'],b['monotonic_ns']):
   dt=(b['monotonic_ns']-a['monotonic_ns'])/1e9;c=total(b)-total(a);assert c>=0
   selected.append({'begin':a['monotonic_ns'],'end':b['monotonic_ns'],'seconds':dt,'commits':c,'commits_s':c/dt})
 assert selected
 seconds=sum(x['seconds'] for x in selected);commits=sum(x['commits'] for x in selected)
 resources=events(p/'run-resources.jsonl');cost={'seconds':0,'cpu_seconds':0,'read_bytes':0,'write_bytes':0,'read_ops':0,'write_ops':0,'intervals':0}
 for a,b in zip(resources,resources[1:]):
  if quiet(a['monotonic_ns'],b['monotonic_ns']):
   dt=(b['monotonic_ns']-a['monotonic_ns'])/1e9
   cpu=(b['process']['cpu_ticks']-a['process']['cpu_ticks'])/os.sysconf('SC_CLK_TCK')
   delta={key:(b['nvme2n1'][index]-a['nvme2n1'][index])*scale for key,index,scale in [('read_bytes',2,512),('write_bytes',6,512),('read_ops',0,1),('write_ops',4,1)]}
   assert all(v>=0 for v in delta.values()) and cpu>=0
   cost['seconds']+=dt;cost['cpu_seconds']+=cpu;cost['intervals']+=1
   for k,v in delta.items():cost[k]+=v
 rates=sorted(x['commits_s'] for x in selected)
 return {'packet':str(p),'selected_intervals':len(selected),'selected_seconds':seconds,'commits':commits,'commits_s':commits/seconds,'one_second_rates':{'p10':rates[int(len(rates)*.1)],'p50':rates[len(rates)//2],'p90':rates[int(len(rates)*.9)]},'recorded_merge_seconds':sum(b-a for a,b in merged)/1e9,'resource_intervals':cost,'average_process_cores':cost['cpu_seconds']/cost['seconds'],'read_Bps':cost['read_bytes']/cost['seconds'],'write_Bps':cost['write_bytes']/cost['seconds'],'read_iops':cost['read_ops']/cost['seconds'],'write_iops':cost['write_ops']/cost['seconds'],'selected_operation_intervals':selected,'merge_intervals':merged}
a=arm(Path('/mnt/ebs-archive/axiom-relational-tx-storage.20261030/representative-axiom-r1'));b=arm(root/'representative-axiom-r1')
keys=['commits_s','average_process_cores','read_Bps','write_Bps','read_iops','write_iops']
result={'state':'PASS','baseline':a,'candidate':b,'change_percent':{k:(b[k]/a[k]-1)*100 for k in keys},'inputs_sha256':inputs,'limitations':['All complete intervals wholly outside recorded merge producer-to-retirement lifecycles; excludes every crossing interval. Other work, including flushes, is permitted.','Independent same-profile runs age differently; this stratification is supporting evidence, not a replacement for complete representative results.','CPU/device counters and operation samples use independently sampled quiet intervals; raw selections and durations are retained. No queue-time/utilization percentage inferred from device time counters.']}
(root/'quiet-comparison.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps({'baseline':{k:a[k] for k in keys+['selected_seconds','selected_intervals']},'candidate':{k:b[k] for k in keys+['selected_seconds','selected_intervals']},'change_percent':result['change_percent']},indent=2))
