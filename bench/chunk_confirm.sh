#!/bin/bash
# CONFIRM chunk_pages 1024 -> 256 on THROUGHPUT. 8 arms, A B B A A B B A.
# WHY THIS SHAPE: t_nondev is already established (-21%, 13.49 -> 10.62us, replicated
# across both sweep phases at each setting, and it is a CPU quantity so drift-immune).
# What is NOT established is the conversion to throughput: the sweep showed 94,123 ->
# 93,307 with pread drifting 71.5 -> 75.4us, i.e. drift larger than the predicted +3.5%.
# So: NOINST (the ship gate) + the CHURN benchmark (85s/arm, not the 10-minute sweeps,
# which exist for CPU attribution and are not needed to measure throughput).
# Each arm rebuilds its data -- chunk_num_pages changes on-disk granularity.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local cp="$2"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/test-data
    echo "=== ARM $tag cp=$cp $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/cc_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
A(){ run "a$1" 1024; }
B(){ run "b$1" 256; }
A 1; B 1; B 2; A 2; A 3; B 3; B 4; A 4
echo "=== CHUNK CONFIRM DONE"
python3 - <<'PY'
import re
def pct(v,p):
    if not v: return 0
    i=(len(v)-1)*p/100.0; lo=int(i); hi=min(lo+1,len(v)-1)
    return v[lo]+(v[hi]-v[lo])*(i-lo)
def one(t):
    L=open(f"bench/results/cc_{t}.log",errors="ignore").read().splitlines()
    rs=[];ws=[];cd=None
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    s=sorted(rs)
    return dict(t=t,n=len(rs),mr=sum(rs)/len(rs) if rs else 0,mw=sum(ws)/len(ws) if ws else 0,
                p10=pct(s,10),p50=pct(s,50),p90=pct(s,90),cd=cd)
order=["a1","b1","b2","a2","a3","b3","b4","a4"]
R=[one(t) for t in order]
print(f"{'arm':4s} {'win':>3s} {'meanR':>8s} {'meanW':>9s} {'p10':>7s} {'p50':>7s} {'p90':>7s} {'churn_s':>8s}")
for r in R: print(f"{r['t']:4s} {r['n']:3d} {r['mr']:8.0f} {r['mw']:9.0f} {r['p10']:7.0f} {r['p50']:7.0f} {r['p90']:7.0f} {str(r['cd']):>8s}")
A=[r for r in R if r['t'][0]=='a']; B=[r for r in R if r['t'][0]=='b']
print("\nGROUPS (n=4)  A=1024 (shipped)  B=256")
for k,lab in (('mr','mean r/s'),('mw','mean w/s'),('p10','p10 r/s'),('p50','p50 r/s'),('p90','p90 r/s'),('cd','churn wall s')):
    a=[r[k] for r in A if r[k] is not None]; b=[r[k] for r in B if r[k] is not None]
    ma,mb=sum(a)/len(a),sum(b)/len(b)
    ov="OVERLAP" if (max(min(a),min(b))<=min(max(a),max(b))) else "NO-OVERLAP"
    print(f"  {lab:14s} 1024={ma:10.1f} [{min(a):.0f}-{max(a):.0f}]  256={mb:10.1f} [{min(b):.0f}-{max(b):.0f}]  {100*(mb-ma)/ma:+7.2f}%  {ov}")
PY
