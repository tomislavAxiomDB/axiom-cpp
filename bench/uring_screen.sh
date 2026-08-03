#!/bin/bash
# SCREEN (not a result): one arm per harvest mode to find which is worth an ABBA.
# Single arms cannot beat this box's ~6-7% drift, so treat ordering as a hint only.
# Same binary every arm; the mode is chosen entirely by env, so no compile lands
# mid-measurement. NOINST: ship/no-ship is decided there.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; shift
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/test-data
    echo "=== ARM $tag [$*] $(date +%H:%M:%S)"
    env "$@" AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/ur_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
run base      AXIOM_URING_READ=0
run blk       AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=0
run spin20    AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=20
run spin100   AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=100
run iopoll    AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=100 AXIOM_URING_IOPOLL=1
run sqpoll    AXIOM_URING_READ=1 AXIOM_URING_SPIN_US=0   AXIOM_URING_SQPOLL=1
echo "=== SCREEN DONE"
python3 - <<'PY'
import re
def pct(v,p):
    if not v: return 0
    i=(len(v)-1)*p/100.0; lo=int(i); hi=min(lo+1,len(v)-1)
    return v[lo]+(v[hi]-v[lo])*(i-lo)
print(f"{'arm':9s} {'win':>3s} {'meanR':>8s} {'meanW':>9s} {'p10R':>7s} {'p50R':>7s} {'p90R':>7s} {'maxR':>7s} {'churn_s':>8s} err")
for t in ("base","blk","spin20","spin100","iopoll","sqpoll"):
    try: L=open(f"bench/results/ur_{t}.log",errors="ignore").read().splitlines()
    except OSError: print(f"{t:9s} (missing)"); continue
    rs=[];ws=[];cd=None;err=0
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if re.search(r'egmentation|Failed to read page|EOPNOTSUPP|Invalid arg',l): err+=1
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if not rs: print(f"{t:9s} (no windows) err={err}"); continue
    s=sorted(rs)
    print(f"{t:9s} {len(rs):3d} {sum(rs)/len(rs):8.0f} {sum(ws)/len(ws):9.0f} "
          f"{pct(s,10):7.0f} {pct(s,50):7.0f} {pct(s,90):7.0f} {s[-1]:7.0f} {str(cd):>8s} {err}")
PY
