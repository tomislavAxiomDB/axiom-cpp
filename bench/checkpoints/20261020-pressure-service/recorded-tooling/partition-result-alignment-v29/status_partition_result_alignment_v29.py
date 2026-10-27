#!/usr/bin/env python3
"""Read the active controller and recent existing samples without touching the engine."""
from pathlib import Path
import json, os, re, sys
R=Path(__file__).resolve().parent
S=R/'ycsb-partition-result-alignment-v29'
def read(p):
    return json.loads(p.read_text()) if p.exists() else None
def tail(p,n=2000000):
    if not p.exists(): return ''
    with p.open('rb') as f:
        f.seek(max(0,p.stat().st_size-n));return f.read().decode(errors='replace')
pipeline=read(R/'partition-result-alignment-v29/continuation-status.json') or read(R/'partition-result-alignment-v29/sequence-status.json') or {}
s=read(S/'series-status.json') or {'state':pipeline.get('state'),'current':next((n for n in ('e5b','a5b') if (S/n/'run-status.json').exists()),None),'completed':[]}
out={'series':s}
if s and s.get('current'):
    p=S/s['current'];out['run']=read(p/'run-status.json');out['identity']=read(p/'native-identity.json')
    lines=tail(p/'run.log').splitlines();progress=[]
    for line in lines:
        match=re.match(r'(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;',line)
        if match:
            utc,elapsed,count=match.groups();elapsed=int(elapsed);count=int(count)
            phase='workload' if any(x in line for x in ('[READ:', '[SCAN:', '[UPDATE:')) else 'load'
            progress.append({'utc':utc,'seconds':elapsed,'operations':count,'phase':phase,'ops_s':count/elapsed if elapsed else None})
    if progress:
        out['progress']=progress[-1]
        if len(progress)>1 and progress[-1]['phase']==progress[-2]['phase'] and progress[-1]['seconds']>progress[-2]['seconds']:
            out['progress']['recent_ops_s']=(progress[-1]['operations']-progress[-2]['operations'])/(progress[-1]['seconds']-progress[-2]['seconds'])
    out['native_result']=read(p/'native-result.json');out['reopen_result']=read(p/'reopen-native-result.json')
    resource=p/('reopen-resources.jsonl' if (p/'reopen-resources.jsonl').exists() else 'resources.jsonl')
    rows=[]
    for line in tail(resource,700000).splitlines():
        try:rows.append(json.loads(line))
        except json.JSONDecodeError:pass
    if rows:
        j=rows[-1];out['resources']={'utc':j['utc'],'pid':j['pid']}
        for key in ('VmRSS','VmHWM'):
            m=re.search(r'^'+key+r':\s*(\d+)',j['status'],re.M)
            if m:out['resources'][key+'_kib']=int(m.group(1))
        if len(rows)>1:
            a=rows[0];dt=(j['monotonic_ns']-a['monotonic_ns'])/1e9
            if dt>0:
                out['resources']['sample_seconds']=dt
                out['resources']['cpu_cores']=(j['cpu_ticks']-a['cpu_ticks'])/os.sysconf('SC_CLK_TCK')/dt
                out['resources']['device_read_MB_s']=(j['device_stat'][2]-a['device_stat'][2])*512/dt/1e6
                out['resources']['device_write_MB_s']=(j['device_stat'][6]-a['device_stat'][6])*512/dt/1e6
    out['completion_lines']=[l for l in lines if l.startswith(('Run throughput','Load throughput','Run operations','Load operations','[axiom-ycsb-read-failures]'))][-6:]
    if (out['run'] or {}).get('state')=='FAILED':out['controller_error']=tail(p/'controller.log',5000)
if '--brief' in sys.argv:
    res=out.get('resources',{});native=out.get('native_result');reopen=out.get('reopen_result')
    out={'arm':s.get('current'),'series':s.get('state'),'completed':s.get('completed'),'run':(out.get('run') or {}).get('state'),'progress':out.get('progress'),'rss_kib':res.get('VmRSS_kib'),'hwm_kib':res.get('VmHWM_kib'),'sample_utc':res.get('utc'),'native_exit':None if not native else native['returncode'],'reopen_exit':None if not reopen else reopen['returncode'],'error':out.get('controller_error')}
out['pipeline']={k:pipeline[k] for k in ('state','current','error') if k in pipeline}
q=read(R/'partition-result-alignment-v29/qualification-status.json') or {}
out['qualification']={k:q[k] for k in ('state','current','error') if k in q}
print(json.dumps(out,indent=None if '--brief' in sys.argv else 2))
