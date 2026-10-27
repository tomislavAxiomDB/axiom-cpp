"""Read bounded log tails; never attach to or change a running native process."""
from pathlib import Path
import json, re, sys

P=Path(__file__).resolve().parent/sys.argv[1]
def tail(path,limit=262144):
    if not path.exists():return ''
    with path.open('rb') as f:
        size=f.seek(0,2);f.seek(max(0,size-limit));data=f.read().decode(errors='replace')
    return data.split('\n',1)[-1] if size>limit else data
def rows(path):
    result=[]
    for line in tail(path).splitlines():
        try:result.append(json.loads(line))
        except json.JSONDecodeError:pass
    return result
out={'packet':str(P)}
if (P/'run-status.json').exists():out['run']=json.loads((P/'run-status.json').read_text())
if P.name=='tx':
    data=rows(P/'diagnostic.jsonl');samples=[r for r in data if r.get('event')=='mixed-sample']
    if samples:
        start=None
        for line in (P/'diagnostic.jsonl').open():
            r=json.loads(line)
            if r.get('event')=='mixed-begin':start=r;break
        sample=samples[-1];warm=sample['monotonic_ns']<start['warmup_end_monotonic_ns'];index=0 if warm else 1
        origin=start['begin_monotonic_ns'] if warm else start['warmup_end_monotonic_ns']
        seconds=(sample['monotonic_ns']-origin)/1e9
        count=sum(v['committed'] for v in sample['stages'][index].values())
        out.update(phase='warmup' if warm else 'measurement',seconds=seconds,committed=count,cumulative_committed_s=count/seconds)
        previous=next((r for r in reversed(samples[:-1]) if sample['monotonic_ns']-r['monotonic_ns']>=30e9 and r['monotonic_ns']>=origin),None)
        if previous:
            old=sum(v['committed'] for v in previous['stages'][index].values())
            out['recent_committed_s']=(count-old)/((sample['monotonic_ns']-previous['monotonic_ns'])/1e9)
        out['wal_errors']=sample.get('read_service',{}).get('wal',{}).get('errors')
    else:
        progress=[r for r in data if r.get('event')=='progress']
        if progress:
            row=progress[-1];out.update(phase=row['phase'],completed=row['completed'],seconds=row['seconds'],cumulative_ops_s=row['completed']/row['seconds'])
    out['terminal_events']=[r for r in data if r.get('event') in ('phase','validation','complete')][-3:]
else:
    lines=tail(P/'run.log',524288).splitlines()
    out['progress_lines']=[line for line in lines if ('operations;' in line or 'ops/sec' in line or 'operations(ops)' in line or 'Run time' in line or 'Load time' in line)][-3:]
    out['errors']=[line for line in lines if any(word in line for word in ('FATAL','Assertion','terminate called','Segmentation fault'))][-3:]
resource=rows(P/'resources.jsonl')
if resource:
    row=resource[-1];out['resource_utc']=row.get('utc');out['native_pid']=row.get('pid')
    out['memory_kib']={k:int(v) for k,v in re.findall(r'^(VmRSS|VmHWM):\s+(\d+)',row.get('status',''),re.M)}
print(json.dumps(out,indent=2))
