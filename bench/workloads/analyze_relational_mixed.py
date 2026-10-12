"""Derive mixed-workload rates without discarding warmup or slow intervals.

Usage: python3 analyze_relational_mixed.py PACKET --window-seconds 60
The native JSONL and comparison receipt remain authoritative. This script only
writes derived mixed-analysis.json and mixed-timeline.csv in that packet.
"""
import argparse,bisect,csv,datetime,hashlib,json,pathlib,statistics
KINDS=('new-order','payment','order-status','delivery','stock-level')
def rows(path):return [json.loads(l) for l in path.read_text().splitlines() if l.strip()]
def digest(path):return hashlib.sha256(path.read_bytes()).hexdigest()
def totals(stages):return {f:sum(t[f] for st in stages for t in st.values()) for f in ('attempts','committed','latency_ns')}
def analyze(root,engine,window):
 path=root/(engine+'.jsonl')
 if not path.exists():return None,[]
 events=rows(path);config=next(r for r in events if r['event']=='config');phases={r['phase']:r for r in events if r['event']=='phase'}
 out={'source':str(path),'source_sha256':digest(path),'profile':config['mixed_profile'],'records':config['records'],'phases':phases,'maintenance':[r for r in events if r['event']=='maintenance'],'complete':events[-1] if events[-1]['event']=='complete' else None,'rolling_window_seconds':window}
 begins=[r for r in events if r['event']=='mixed-begin'];samples=[r for r in events if r['event']=='mixed-sample'];curve=[]
 if not begins:return out,curve
 b=begins[0];previous={'monotonic_ns':b['begin_monotonic_ns'],'stages':[{k:{'attempts':0,'committed':0,'latency_ns':0} for k in KINDS} for _ in range(2)],'read_service':b['read_service'],**b['process_io']}
 times=[0.0];cumulative=[0];warm=config['mixed_profile']['warmup_seconds']
 for sample in samples:
  seconds=(sample['monotonic_ns']-previous['monotonic_ns'])/1e9
  t=(sample['monotonic_ns']-b['begin_monotonic_ns'])/1e9
  now=totals(sample['stages']);old=totals(previous['stages']);attempts=now['attempts']-old['attempts'];commits=now['committed']-old['committed']
  assert seconds>0 and attempts>=0 and commits>=0
  row={'engine':engine,'elapsed_s':t,'interval':'warmup' if t<warm else 'measurement','seconds':seconds,'attempts_s':attempts/seconds,'committed_s':commits/seconds,'attempts':now['attempts'],'committed':now['committed'],'interval_mean_attempt_us':(now['latency_ns']-old['latency_ns'])/attempts/1000 if attempts else None}
  for kind in KINDS:
   for f in ('attempts','committed'):
    delta=sum(st[kind][f] for st in sample['stages'])-sum(st[kind][f] for st in previous['stages']);row[kind+'_'+f+'_s']=delta/seconds
  for field in ('process_read_bytes','process_write_bytes'):
   delta=sample[field]-previous[field];assert delta>=0;row[field+'_s']=delta/seconds
  if engine=='axiom':
   for kind in ('get','scan'):
    ops=sample['read_service'][kind+'_device_ops']-previous['read_service'][kind+'_device_ops'];ns=sample['read_service'][kind+'_device_ns']-previous['read_service'][kind+'_device_ns']
    row[kind+'_device_ops_s']=ops/seconds;row[kind+'_device_mean_us']=ns/ops/1000 if ops else None
  times.append(t);cumulative.append(now['committed'])
  start=bisect.bisect_left(times,max(0,t-window));span=t-times[start]
  row['rolling_committed_s']=(now['committed']-cumulative[start])/span if span else None
  row['rolling_span_s']=span;curve.append(row);previous=sample
 if samples:
  out['mixed_observed_seconds']=times[-1];out['all_interval_committed']=cumulative[-1];out['all_interval_committed_s']=cumulative[-1]/times[-1]
  out['mixed_io']={f:samples[-1][f]-b['process_io'][f] for f in ('process_read_bytes','process_write_bytes')}
  out['read_service_before']=b['read_service'];out['read_service_after']=samples[-1]['read_service']
 for name in ('mixed-warmup','mixed-measurement'):
  selected=[r for r in curve if r['interval']==('warmup' if name.endswith('warmup') else 'measurement') and r['rolling_span_s']>=window*.9]
  if selected:
   values=[r['rolling_committed_s'] for r in selected];out[name+'_rolling']={'min':min(values),'median':statistics.median(values),'max':max(values),'samples':len(values),'standard_deviation':statistics.pstdev(values)}
 resource=[r for r in events if r['event']=='resources']
 if resource:out['resources']=resource[0]
 return out,curve

def main():
 parser=argparse.ArgumentParser();parser.add_argument('packet',type=pathlib.Path);parser.add_argument('--window-seconds',type=float,required=True);args=parser.parse_args();root=args.packet
 state=json.loads((root/'comparison.json').read_text());report={'packet':str(root),'analyzed_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'comparison_state':state['state'],'engines':{},'claims':'Comparison acceptance requires both native validators, clean reopen, raw permission restoration and filesystem calibrations to pass. Rolling rates retain warmup; elapsed duration alone does not establish steady state. Per-type throughput follows the fixed mix and is not an isolated single-type service rate.'};curves=[]
 for engine in ('axiom','rocksdb'):
  result,curve=analyze(root,engine,args.window_seconds)
  if result:report['engines'][engine]=result;curves.extend(curve)
 if all(report['engines'].get(e,{}).get('complete',{} ) for e in ('axiom','rocksdb')):
  a,r=(report['engines'][e] for e in ('axiom','rocksdb'));assert a['profile']==r['profile'] and a['records']==r['records']
  report['ratios']={p:a['phases'][p]['committed_s']/r['phases'][p]['committed_s'] for p in ('mixed-warmup','mixed-measurement')}
  report['by_type_ratios']={p:{k:a['phases'][p]['by_type'][k]['committed_s']/r['phases'][p]['by_type'][k]['committed_s'] for k in KINDS} for p in ('mixed-warmup','mixed-measurement')}
  report['load_ratio']=a['phases']['load']['calls_s']/r['phases']['load']['calls_s']
 destination=root/'mixed-analysis.json';destination.write_text(json.dumps(report,indent=2)+'\n')
 if curves:
  fields=list(dict.fromkeys(k for row in curves for k in row))
  with (root/'mixed-timeline.csv').open('w') as f:
   writer=csv.DictWriter(f,fieldnames=fields);writer.writeheader();writer.writerows(curves)
 print(json.dumps({'comparison_state':state['state'],'engines':{e:{k:v for k,v in r.items() if k in ('records','mixed_observed_seconds','all_interval_committed','all_interval_committed_s','mixed-warmup_rolling','mixed-measurement_rolling')} for e,r in report['engines'].items()},'ratios':report.get('ratios')}))
if __name__=='__main__':main()
