#!/bin/bash
# Does the -8.07us per-Get CPU win convert ANYWHERE? The churn ABBA said no on reads
# (p50 +0.02%) because there reads are DEVICE-SHARE limited: ~52,900 r/s against a ~95,000
# device ceiling, with compaction taking the rest. Removing CPU from a Get that then waits
# longer on a contended device buys nothing.
# The quiesced regime is different: t_nondev is 15us of a ~90us Get and depth is 6.7/8, so
# reads there ARE partly CPU-limited. That is where dt/(t_nondev+t_dev) predicts ~+9%.
# NOINST (ship gate). t_nondev/gseg compile out, so measure the POST-LOAD SWEEP RATE from
# the unconditional progress lines -- keys/s over a fixed 5M-key sweep with no writes and no
# compaction. 4 arms A B B A. 5M keys so each arm is ~3 min.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local cp="$2"; local nh="$3"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/churn-data build-noinst/tiered-data
    echo "=== ARM $tag cp=$cp nohuf=$nh $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_SEP_NOHUF=$nh AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 \
      AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 5000000 --churn-ops 1 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 > "bench/results/qc_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
run a1 1024 0; run b1 128 1; run b2 128 1; run a2 1024 0
echo "=== QUIESCED CONFIRM DONE"
python3 - <<'PY'
import re
def sweeprate(t):
    L=open(f"bench/results/qc_{t}.log",errors="ignore").read().splitlines()
    out={}
    for ph in ("post-load","at-rest"):
        pts=[]
        for l in L:
            m=re.search(rf'\[([\d.]+) s\] {ph} sweep (\d+)/(\d+)',l)
            if m: pts.append((float(m.group(1)),int(m.group(2))))
        if len(pts)>=3:
            # skip the first interval (spin-up), use the rest
            r=[(pts[i][1]-pts[i-1][1])/(pts[i][0]-pts[i-1][0]) for i in range(2,len(pts)) if pts[i][0]>pts[i-1][0]]
            if r: out[ph]=sum(r)/len(r)
    return out
print(f"{'arm':4s} {'post-load keys/s':>17s} {'at-rest keys/s':>15s}")
R={}
for t in ("a1","b1","b2","a2"):
    s=sweeprate(t); R[t]=s
    print(f"{t:4s} {s.get('post-load',0):17.0f} {s.get('at-rest',0):15.0f}")
for ph in ("post-load","at-rest"):
    a=[R[t][ph] for t in ("a1","a2") if ph in R.get(t,{})]
    b=[R[t][ph] for t in ("b1","b2") if ph in R.get(t,{})]
    if len(a)==2 and len(b)==2:
        ma,mb=sum(a)/2,sum(b)/2
        ov="OVERLAP" if (max(min(a),min(b))<=min(max(a),max(b))) else "NO-OVERLAP"
        print(f"\n{ph}: shipped={ma:.0f} [{min(a):.0f}-{max(a):.0f}]  best={mb:.0f} [{min(b):.0f}-{max(b):.0f}]  {100*(mb-ma)/ma:+.2f}%  {ov}")
PY
