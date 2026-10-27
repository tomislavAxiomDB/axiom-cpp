#!/usr/bin/env python3
"""Compare identical ten-second load intervals over matched inserted-record ranges."""
import datetime,json,re,statistics
from pathlib import Path
R=Path(__file__).resolve().parent
paths={'september_rerun':R/'september-control/a5b','v23':R/'ycsb-size-distance-v23-full5b/a5b','before_v23':R/'ycsb-rolling-pressure-5b/a5b','september_original':Path('/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/runs/A')}
result={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'range_records':[500000000,2500000000],'runs':{},'caveats':['Rates use complete10-second intervals wholly within0.5B–2.5B inserted records.','Time at2.5B is linearly interpolated between adjacent progress reports.','Merge input is scheduled payload, counted once; not actual read-plus-write device traffic. Cutoff follows the progress heartbeat and has up to10-second boundary uncertainty.','September uses schedulerOFF/FPR2.5%; current versions use pressureON/FPR5%.','This establishes additional work and slower intervals, not a decomposition of their causal contribution.']}
for name,p in paths.items():
 progress=[];last=0;plans={};folds={}
 for line in (p/'run.log').open():
  if line.startswith('Load throughput'):break
  m=re.match(r'^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d (\d+) sec: (\d+) operations;',line)
  if m:
   t,last=map(int,m.groups());progress.append((t,last))
  if last>2500000000:break
  m=re.search(r'cooperative-plan out=bucket-(\d+).*?input-work-bytes=(\d+)',line)
  if m:
   tier=1+(int(m[1])-32)//8;plans[tier]=plans.get(tier,0)+int(m[2])
  if 'fold-claim ' in line:
   f=dict(re.findall(r'([\w-]+)=(\d+)',line))
   if 'resident-pages' in f:
    tier=f['destination-tier'];folds[tier]=folds.get(tier,0)+int(f['resident-pages'])*4096
 rates=[(b[1]-a[1])/(b[0]-a[0]) for a,b in zip(progress,progress[1:]) if a[1]>=500000000 and b[1]<=2500000000]
 a,b=next((a,b) for a,b in zip(progress,progress[1:]) if a[1]<2500000000<=b[1])
 elapsed=a[0]+(2500000000-a[1])/(b[1]-a[1])*(b[0]-a[0])
 result['runs'][name]={'packet':str(p),'seconds_at_2_5b_approx':elapsed,'intervals':len(rates),'max_ops_s':max(rates),'p90_ops_s':sorted(rates)[int(.9*(len(rates)-1))],'median_ops_s':statistics.median(rates),'intervals_above_5_7m':sum(x>5700000 for x in rates),'intervals_below_1m':sum(x<1000000 for x in rates),'planned_input_bytes_by_destination':plans,'resident_fold_input_bytes_by_destination':folds}
for dest in (R,Path('/home/ubuntu/axiom-pressure-service-results.20261020'),Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')):
 (dest/'geometric-v24-load-interval-evidence.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps({k:{x:v[x] for x in ('seconds_at_2_5b_approx','p90_ops_s','intervals')} for k,v in result['runs'].items()}))
