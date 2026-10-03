import re,sys,json
# usage: flushcycle.py RESULT_DIR lo hi ; prints flush cycles (flush.produce then tier-0 merge phases) in run-time window
R=sys.argv[1]; lo=float(sys.argv[2]); hi=float(sys.argv[3])
E=None
for l in open(R+'/phases.jsonl'):
    if '"run_epoch"' in l[:40]:
        E=json.loads(l)['unix_us']; break
pat=re.compile(r'begin_unix_us=(\d+) end_unix_us=(\d+) .*?elapsed_us=(\d+) phase=(\S+) subject=(\S+)')
want=('flush.produce','merge.producers.complete','route.drain.complete','merge-retire-delete')
for l in open(R+'/run.log',errors='replace'):
    if not l.startswith('[axiom-phase]'): continue
    m=pat.search(l)
    if not m: continue
    b,e,el,ph,sub=m.groups()
    t=(int(b)-E)/1e6
    if lo<=t<=hi and ph in want and int(el)>2000:
        print(f'{t:8.2f} {int(el)/1000:7.1f}ms {ph:26s} {sub.rsplit("/",1)[-1][:24]}')
