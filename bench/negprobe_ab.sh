#!/bin/bash
# Does freeing the ~1.02 cores burned by the unthrottled negative probers give the
# readers their CPU back? A/B on AXIOM_NEG_PROBE_RATE (0 = old unpaced behaviour).
# Unpinned writer this time -- the point is the end-to-end effect at full tilt.
# ABBA so drift cancels; the effect could be small.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local rate="$2"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  AXIOM_NEG_PROBE_RATE=$rate  $(date +%H:%M:%S)"
    AXIOM_NEG_PROBE_RATE="$rate" AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/np_${tag}.log" 2>&1
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}
run old1 0
run new1 2000
run new2 2000
run old2 0
echo "=== NEGPROBE ABBA COMPLETE"
