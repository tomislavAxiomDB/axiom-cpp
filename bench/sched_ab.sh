#!/bin/bash
# Is kyber costing us read depth? It shrinks in-flight allowance per DOMAIN to hit a
# latency target, and its read domain cannot distinguish our 4KiB foreground Gets from
# compaction's large sequential reads. read_lat_nsec on this box is 200us (10x tighter
# than the 2ms default); compaction reads take 600us+, so the read domain misses its
# target during every merge and kyber throttles depth for ALL reads.
#
# Restores kyber at the end regardless of outcome (trap on EXIT).
set -u
cd /root/axiom-cpp
ORIG=$(sed 's/.*\[\(.*\)\].*/\1/' /sys/block/vda/queue/scheduler)
restore() { echo "$ORIG" > /sys/block/vda/queue/scheduler 2>/dev/null; \
            echo "=== restored scheduler to $(cat /sys/block/vda/queue/scheduler)"; }
trap restore EXIT
echo "=== original scheduler: $ORIG"
for sched in kyber none mq-deadline; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    if ! echo "$sched" > /sys/block/vda/queue/scheduler 2>/dev/null; then
        echo "=== ARM $sched SKIPPED (cannot set)"; continue
    fi
    rm -rf build/test-data
    echo "=== ARM $sched  (now: $(cat /sys/block/vda/queue/scheduler))  $(date +%H:%M:%S)"
    AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/sched_${sched}.log" 2>&1
    echo "=== ARM $sched done $(date +%H:%M:%S)"
done
echo "=== SCHEDAB COMPLETE"
