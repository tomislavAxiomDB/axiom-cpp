#!/bin/bash
# CONFIRM base(pread) vs blk(io_uring, blocking harvest). The screen put blk at
# +9.1% mean reads, which is barely above this box's 6-7% drift, so a single arm
# cannot carry it. 8 arms, ABBA-doubled (A B B A A B B A) so linear drift cancels
# and each group gets 4 samples. Same binary throughout; the arm is chosen by env.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local n="$2"; shift 2
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/test-data
    echo "=== ARM ${tag}${n} $(date +%H:%M:%S)"
    env "$@" AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/uc_${tag}${n}.log" 2>&1
    echo "=== ARM ${tag}${n} rc=$? $(date +%H:%M:%S)"
}
A() { run base "$1" AXIOM_URING_READ=0; }
B() { run blk  "$1" AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=0; }
A 1; B 1; B 2; A 2; A 3; B 3; B 4; A 4
echo "=== CONFIRM DONE"
python3 - <<'PY'
import re,statistics as st
def pct(v,p):
    if not v: return 0
    i=(len(v)-1)*p/100.0; lo=int(i); hi=min(lo+1,len(v)-1)
    return v[lo]+(v[hi]-v[lo])*(i-lo)
def one(tag):
    L=open(f"bench/results/uc_{tag}.log",errors="ignore").read().splitlines()
    rs=[];ws=[];cd=None;err=0
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if re.search(r'egmentation|Failed to read page',l): err+=1
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    s=sorted(rs)
    return dict(tag=tag,n=len(rs),mr=sum(rs)/len(rs),mw=sum(ws)/len(ws),
                p10=pct(s,10),p50=pct(s,50),p90=pct(s,90),mx=s[-1] if s else 0,cd=cd,err=err)
order=["base1","blk1","blk2","base2","base3","blk3","blk4","base4"]
R=[one(t) for t in order]
print(f"{'arm':7s} {'win':>3s} {'meanR':>8s} {'meanW':>9s} {'p10':>7s} {'p50':>7s} {'p90':>7s} {'max':>7s} {'churn_s':>8s} err")
for r in R: print(f"{r['tag']:7s} {r['n']:3d} {r['mr']:8.0f} {r['mw']:9.0f} {r['p10']:7.0f} {r['p50']:7.0f} {r['p90']:7.0f} {r['mx']:7.0f} {str(r['cd']):>8s} {r['err']}")
A=[r for r in R if r['tag'].startswith('base')]; B=[r for r in R if r['tag'].startswith('blk')]
print("\nGROUPS (n=4 each)")
for k,lab in (('mr','mean r/s'),('mw','mean w/s'),('p10','p10 r/s'),('p50','p50 r/s'),('p90','p90 r/s'),('cd','churn wall s')):
    a=[r[k] for r in A if r[k] is not None]; b=[r[k] for r in B if r[k] is not None]
    ma,mb=sum(a)/len(a),sum(b)/len(b)
    ov = "OVERLAP" if (max(min(a),min(b)) <= min(max(a),max(b))) else "NO-OVERLAP"
    print(f"  {lab:14s} base={ma:10.1f} [{min(a):.0f}-{max(a):.0f}]  ring={mb:10.1f} [{min(b):.0f}-{max(b):.0f}]  {100*(mb-ma)/ma:+7.2f}%  {ov}")
print(f"\n  base r/s spread {100*(max(r['mr'] for r in A)-min(r['mr'] for r in A))/min(r['mr'] for r in A):.1f}%"
      f"   ring r/s spread {100*(max(r['mr'] for r in B)-min(r['mr'] for r in B))/min(r['mr'] for r in B):.1f}%")
PY
