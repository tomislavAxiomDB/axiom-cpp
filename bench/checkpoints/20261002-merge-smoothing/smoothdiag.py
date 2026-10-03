import re,sys,statistics as st
R='/home/ubuntu/axiom-smooth2-run.20261002.32nb_o6x/growth.growth-32nb-o6x/runs/axiom-on-growth-32nb-o6x'
OFF=1963.4
pat=re.compile(r'^\[merge-smoothing\] (.*)$')
rows=[];bad=0
for l in open(R+'/run.log',errors='replace'):
    m=pat.match(l)
    if not m: continue
    try:
        kv=dict(x.split('=',1) for x in m.group(1).split())
        rows.append({k:float(v) for k,v in kv.items()})
    except Exception: bad+=1
print('samples',len(rows),'unparsable',bad)
names=['load','100k','200k','350k','500k','r350k','r200k']
def ph(t):
    if t<0: return 'load'
    i=int(t//1200); return names[1+i] if i<6 else None
acc={}
for r in rows:
    t=r['elapsed_ms']/1000-OFF; p=ph(t)
    if p: acc.setdefault(p,[]).append(r)
print(f"{'phase':6} {'n':>5} {'ingest MB/s':>11} {'floor MB/s':>10} {'bg mean MB/s':>12} {'bg med':>7} {'bg/floor':>8} {'amp':>5} {'in':>6} {'cpu-out':>7} {'idle':>6} {'calls/s':>8}")
for p in names:
    a=acc.get(p,[])
    if not a: continue
    f=lambda k: [x[k] for x in a]
    bg=[x['cmp_rd_Bps']+x['cmp_wr_Bps'] for x in a]
    m=lambda v: sum(v)/len(v)
    print(f"{p:6} {len(a):5d} {m(f('ingest_Bps'))/1e6:11.2f} {m(f('floor_Bps'))/1e6:10.1f} {m(bg)/1e6:12.1f} {st.median(bg)/1e6:7.1f} {m(bg)/max(1,m(f('floor_Bps'))):8.2f} {m(f('amp_cum')):5.1f} {m(f('callers_inside')):6.1f} {m(f('callers_outside_cpu')):7.2f} {m(f('callers_idle')):6.1f} {m(f('calls_ps'))/1e3:7.0f}k")
