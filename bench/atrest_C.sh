#!/bin/bash
# WHY. The author asks why at-rest synchronous point lookups "do just fine" when under
# load we sit at ~63% of the device. The recorded at-rest claim was about LATENCY
# PERCENTILES (quiesced p50 65.5us vs device 67.1us), which says nothing about depth or
# utilisation. The hypothesis is that the depth-stealing term C (per-Get non-device time)
# is a FUNCTION OF WRITE ACTIVITY -- ~22 filter lookups per Get across every live memtable
# set x shard, and live sets are created by write/flush backlog (cf. task #71: memtable
# prefix linear in write rate, 23.4us per M puts/s). At rest there are almost none.
# PREDICTION: C collapses, qd -> ~8, r/s approaches the fio depth-8 ceiling (~97,804 iops).
# --churn-ops 1 so it loads then goes straight to the read sweep: no churn, no concurrent
# writes, compaction quiesced. INSTRUMENTED build: we need gseg/io[], which noinst omits.
set -u
cd /root/axiom-cpp
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 1 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 > bench/results/atrest.log 2>&1
echo "=== RUN rc=$? $(date +%H:%M:%S)"
