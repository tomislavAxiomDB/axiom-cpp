#!/bin/bash
# Does partitioning the CPUs cut reader WAKE LATENCY (rdrq ~37us/get)?
#
# Readers get the top N cores exclusively; writers/flush/compaction get the rest.
# Rationale and the arithmetic that ruled out spinning are at the AXIOM_READER_CPUS
# block in src/main.cpp. Short version: the wait is burstiness, not capacity (system
# CPU peaks 81% with ~1.5 cores idle; 26.5% of samples had 16+ runnable on 8 cores),
# and readers only need 1.5-1.8 cores of CPU.
#
# 0 = unpartitioned control. Watch rdrq (should fall) AND r/s (should rise) AND w/s
# (writers are now confined, so this is where the bill arrives).
set -u
cd /root/axiom-cpp
for n in 0 2 3 4; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM rc$n  reader-cpus=$n  $(date +%H:%M:%S)"
    if [ "$n" = "0" ]; then unset AXIOM_READER_CPUS; else export AXIOM_READER_CPUS=$n; fi
    AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/rc_${n}.log" 2>&1
    echo "=== ARM rc$n done $(date +%H:%M:%S)"
done
echo "=== READERCPUS COMPLETE"
