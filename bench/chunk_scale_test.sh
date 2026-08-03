#!/bin/bash
# FALSIFIABLE TEST OF THE sqrt(P) LAW.
# The 4-point fit at 20M keys gave t_nondev = 8.4us + 9.5ns*seps + 0.54ns*nchunks.
# With seps ~ C/2 and nchunks ~ P/C, minimising gives C* = sqrt(2*b*P/a) ~ 0.337*sqrt(P).
#   20M keys, P ~ 480,000 pages -> C* ~ 234   (measured optimum: 256)  CONSISTENT
#    5M keys, P ~ 120,000 pages -> C* ~ 117   (PREDICTION: optimum moves to ~128)
# If the optimum at 5M is 128 rather than 256, the law holds and chunk_num_pages should be
# DERIVED from the run's page count instead of hardcoded. If the optimum stays at 256, the
# fit is a coincidence at one scale and a constant is the right answer after all.
# INSTRUMENTED build: t_nondev/seps/nchunks are the metrics, and they are CPU quantities,
# so they do not need the ABBA treatment device numbers do.
set -u
cd /root/axiom-cpp
run() {
    local cp="$1"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM 5M cp=$cp $(date +%H:%M:%S)"
    AXIOM_CHUNK_PAGES=$cp AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 5000000 --churn-ops 1 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 > "bench/results/scal_${cp}.log" 2>&1
    echo "=== ARM 5M cp=$cp rc=$? $(date +%H:%M:%S)"
}
for cp in 512 256 128 64; do run $cp; done
echo "=== SCALE TEST DONE"
python3 - <<'PY'
import re
print(f"{'chunkP':>6s} {'phase':>9s} {'t_nondev':>9s} {'seps':>7s} {'nchunks':>8s} {'span':>7s} {'reads/s':>8s} {'qd':>5s}")
best=None
for cp in (512,256,128,64):
    try: L=open(f"bench/results/scal_{cp}.log",errors="ignore").read().splitlines()
    except OSError: continue
    ph={}
    for l in L:
        m=re.search(r'(post-load|at-rest)-rd ',l)
        if not m: continue
        g=lambda k,d=0.0:(float(re.search(rf'{k}=([\d.]+)',l).group(1)) if re.search(rf'{k}=([\d.]+)',l) else d)
        ph.setdefault(m.group(1),[]).append((g('t_nondev'),g('seps/call'),g('nchunks'),g('span/call'),g('reads/s'),g('qd')))
    for name,R in ph.items():
        n=len(R); m=[sum(x[i] for x in R)/n for i in range(6)]
        print(f"{cp:6d} {name:>9s} {m[0]:9.2f} {m[1]:7.1f} {m[2]:8.0f} {m[3]:7.1f} {m[4]:8.0f} {m[5]:5.2f}")
        if name=="post-load" and (best is None or m[0]<best[1]): best=(cp,m[0])
if best: print(f"\nMEASURED OPTIMUM at 5M keys: chunk_pages={best[0]} (t_nondev {best[1]:.2f}us)")
print("PREDICTED by 0.337*sqrt(P), P~120,000: ~117 -> expect 128 to win")
PY
