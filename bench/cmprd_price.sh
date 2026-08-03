#!/bin/bash
# Price AXIOM_CMPRD_MAX 2 (shipped default) vs 1, ABBA-counterbalanced.
# WHY THIS AND NOT THE READ PATH: reads are at their structural frontier --
# qd8.0/8 during merges, and cmp-idle's qd6.4 is fully explained by 18us/Get of
# non-device time whose largest single fix is worth +2.3% (under this box's 7.5%
# drift). The remaining lever is the DEVICE SPLIT: fio priced 200 MiB/s of 64KiB
# compaction reads at 44.6% of foreground 4KiB iops (~218 reads/s per MiB/s).
# NOINST build: ship/no-ship is decided there, and it is >=13.6% faster with a
# different bottleneck. Consequence: io[] is compiled out, so merge vs cmp-idle
# windows are classified BY READ RATE, not by cmp-rd presence. Stated, not hidden.
set -u
cd /root/axiom-cpp
arm() {
    local tag="$1"; local cap="$2"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/test-data
    echo "=== ARM $tag cap=$cap  $(date +%H:%M:%S)"
    AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=$cap AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/cp_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
arm cap2_a 2
arm cap1_a 1
arm cap1_b 1
arm cap2_b 2
echo "=== ALL ARMS DONE"
python3 - <<'PY'
import re
def one(tag):
    try: L=open(f"bench/results/cp_{tag}.log",errors="ignore").read().splitlines()
    except OSError: return None
    rs=[];ws=[];cd=None;crash=0
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if re.search(r'egmentation|bort|ssertion',l): crash+=1
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr:
            ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if not rs: return None
    lo=[r for r in rs if r<35000]; hi=[r for r in rs if r>=55000]
    return dict(tag=tag,n=len(rs),mr=sum(rs)/len(rs),mw=sum(ws)/len(ws),
                lo=sum(lo)/len(lo) if lo else 0,nlo=len(lo),
                hi=sum(hi)/len(hi) if hi else 0,nhi=len(hi),cd=cd,crash=crash)
R=[one(t) for t in ("cap2_a","cap1_a","cap1_b","cap2_b")]
print(f"{'arm':8s} {'win':>4s} {'meanR':>8s} {'meanW':>10s} {'mergeR':>8s} {'n':>4s} {'idleR':>8s} {'n':>4s} {'churn_s':>8s} crash")
for r in R:
    if not r: print("  (missing arm)"); continue
    print(f"{r['tag']:8s} {r['n']:4d} {r['mr']:8.0f} {r['mw']:10.0f} {r['lo']:8.0f} {r['nlo']:4d} "
          f"{r['hi']:8.0f} {r['nhi']:4d} {str(r['cd']):>8s} {r['crash']}")
g=[r for r in R if r]
c2=[r for r in g if r['tag'].startswith('cap2')]; c1=[r for r in g if r['tag'].startswith('cap1')]
if len(c2)==2 and len(c1)==2:
    def av(x,k): return sum(r[k] for r in x)/len(x)
    print("\nABBA means (cap2 = shipped default, cap1 = tighter compaction-read gate)")
    for k,lab in (('mr','mean r/s'),('mw','mean w/s'),('lo','merge-window r/s'),('hi','cmp-idle r/s')):
        a,b=av(c2,k),av(c1,k)
        print(f"  {lab:20s} cap2={a:10.0f}  cap1={b:10.0f}  {100*(b-a)/a if a else 0:+7.2f}%")
    for x,lab in ((c2,'cap2'),(c1,'cap1')):
        sp=[r['mr'] for r in x]
        print(f"  {lab} within-group r/s spread: {100*(max(sp)-min(sp))/min(sp):.1f}%")
PY
