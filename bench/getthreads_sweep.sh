#!/bin/bash
# READER THREAD COUNT SWEEP.
#
# WHY. Tonight's device sweep found the read ceiling needs ~16 concurrent requests:
#   8 threads 94,405 iops p50 72us | 16 threads 100,016 p50 103us | 32 threads 100,017 p50 149us
# We issue from 8 reader threads, and each Get spends ~18us OFF-device (routing, decode,
# memtable probe), so by Little's law the real device depth is 8*t_dev/(t_cpu+t_dev) < 8 --
# we cannot reach the knee with 8 threads even in principle.
#
# The CPU accounting says the headroom is there: axiom-get n8/cpu0.94/rq0.87 -- eight reader
# threads holding under ONE core with 0.87 thread-equivalents queued, while the process uses
# 3.2-6.5 of 8 cores. Free cores exist and readers are not getting them.
#
# WHAT TO WATCH FOR: more reader threads also compete with WRITERS for CPU, so this is not
# free. Report w/s alongside r/s -- an arm that gains reads by starving writes has moved
# along the frontier, not lifted it. Space amp is the third check: if it climbs, compaction
# is losing CPU and deferring work, which inflates both rates dishonestly.
set -u
cd /root/axiom-cpp
arm() {
    local n="$1" tag="gt${n}_$2"
    rm -rf build/churn-data
    echo "=== ARM $tag get-threads=$n $(date +%H:%M:%S)"
    ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads "$n" \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/gt_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
# 8 first and last: a control pair bracketing the sweep, so device drift over the ~30 min
# shows up as a difference between two identical arms instead of contaminating the trend.
for n in 8 12 16 24; do arm "$n" r1; done
arm 8 r2
echo "=== GETTHREADS DONE"
