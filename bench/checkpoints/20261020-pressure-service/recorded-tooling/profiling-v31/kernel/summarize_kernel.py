#!/usr/bin/python3
import collections,json,pathlib,sys
p=pathlib.Path(sys.argv[1]);m=json.loads((p/'metadata.json').read_text());s=json.loads((p/'scheduler.json').read_text());d=json.loads((p/'device.json').read_text());seconds=m['capture_seconds']
groups=collections.defaultdict(collections.Counter)
for r in s['threads'].values():
 for k in ['running','blocked','runnable','unknown','switches','wakes','sampled']:groups[r['comm']][k]+=r[k]
 for k in ['threads']:groups[r['comm']][k]+=1
io=collections.defaultdict(collections.Counter)
for r in d['io']:
 for k in ['issued','complete','bytes','service_ns','errors']:io[r['op']][k]+=r[k]
 io[r['op']]['max_ns']=max(io[r['op']]['max_ns'],r['max_ns'])
for r in io.values():
 r['GB_per_sec']=r['bytes']/1e9/seconds;r['mean_us']=r['service_ns']/1000/r['complete'] if r['complete'] else None;r['mean_request_bytes']=r['bytes']/r['complete'] if r['complete'] else None
stacks=collections.defaultdict(lambda:collections.Counter())
for r in s['stacks']:
 sym=next((x for x in r['user_symbols'] if 'axiom::' in x),'NO_AXIOM_USER_FRAME')
 stacks[(r['comm'],sym)]['sampled_blocked_ns']+=r['blocked'];stacks[(r['comm'],sym)]['sampled_count']+=r['count']
bythread=[]
for tid,r in s['threads'].items():
 z=dict(tid=int(tid),**r);z['cpu_fraction_of_window']=r['running']/1e9/seconds;bythread.append(z)
coverage={}
before=json.loads((p/'threads-before.json').read_text());after=json.loads((p/'threads-after.json').read_text())
for tid,r in after.items():
 if tid not in before:continue
 pre=before[tid]['stat'].rsplit(')',1)[1].split();post=r['stat'].rsplit(')',1)[1].split();coverage[tid]=dict(comm=r['comm'].strip(),proc_cpu_seconds=(int(post[11])+int(post[12])-int(pre[11])-int(pre[12]))/100,note='proc brackets include compile and attach; not exact capture interval')
out=dict(metadata=m,groups={k:dict(v) for k,v in groups.items()},cpu_equivalent=sum(r['running'] for r in s['threads'].values())/1e9/seconds,runnable_equivalent=sum(r['runnable'] for r in s['threads'].values())/1e9/seconds,io={k:dict(v) for k,v in io.items()},average_dispatched_concurrency=(sum(r['service_ns'] for r in d['io'])+sum(r['service_ns_to_end'] for r in d['open_requests']))/1e9/seconds if d['events']['2']=='0' else None,depth_mean=sum(x[1] for x in d['depth_samples'])/len(d['depth_samples']) if d['depth_samples'] else None,depth_max=max((x[1] for x in d['depth_samples']),default=None),events=d['events'],stack_attribution=[dict(comm=k[0],frame=k[1],**v) for k,v in sorted(stacks.items(),key=lambda x:x[1]['sampled_blocked_ns'],reverse=True)],threads_by_cpu=sorted(bythread,key=lambda x:x['running'],reverse=True),proc_bracket=coverage)
# Request residence integral is valid only without reissue/requeue or map drops.
valid=not any(d['events'][str(k)] for k in [2,5]) and not any(m['diagnostics'][str(k)] for k in [8,9,10])
out['average_dispatched_concurrency']=(sum(r['service_ns'] for r in d['io'])+sum(r['service_ns_to_end'] for r in d['open_requests']))/1e9/seconds if valid else None
(p/'summary.json').write_text(json.dumps(out,indent=2)+'\n')
print(json.dumps({k:out[k] for k in ('cpu_equivalent','runnable_equivalent','io','average_dispatched_concurrency','depth_mean','depth_max','events')},indent=2))
