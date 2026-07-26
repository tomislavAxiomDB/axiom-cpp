#!/bin/bash
# D1 (scout): compaction threads 1/2/4/8, everything else fixed.
# D5 rides along: devsample.sh attaches to each run for device-vs-process truth.
#
# WHY THIS IS THE EXPERIMENT. main.cpp defaults compaction_threads=1, and every churn
# measurement this session ran that way against --flush-threads 20 -- one merge thread
# fed by twenty flushers, with four tiers simultaneously over their merge trigger
# (t0:17/4 t1:5/4 t2:4/4 t3:2/4). The D6 fio matrix has now ruled out the device as the
# constraint: throughput is flat across 1..20 write streams at every block size, the
# whole block-size lever is 5.8%, and 256KiB already captures 5.0 of it. So the 39-44%
# drain gain from 256KiB was not bandwidth -- most likely it was fewer write syscalls on
# the ONE serialized merge thread. If that is right, compaction concurrency is the lever.
#
# --fixed-keyspace makes this RocksDB's Test 5 `overwrite`: pure overwrite on a
# pre-populated DB with the key space constant, so the LSM shape does not reshape
# underneath the measurement (we watched L2/L3 widen mid-churn in the ABBA runs).
#
# SCOUT, n=1 per arm -- explicitly NOT a result. Churn CV is ~12%, so only a large
# effect is readable here; whatever wins gets n=3 against the baseline afterwards.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

LOAD=${LOAD:-50000000}
OPS=${OPS:-60000000}

for CT in 1 2 4 8; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  LOG=$SP/d1_ct${CT}.log
  echo "RUNSTART ct=$CT log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load "$LOAD" --churn-ops "$OPS" --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads "$CT" --skip-verify > "$LOG" 2>&1 &
  DBPID=$!
  # D5: sample device vs process from outside, for this run only.
  ( sleep 3; bash bench/devsample.sh "$DBPID" 2 "$SP/d1_ct${CT}_dev.csv" > "$SP/d1_ct${CT}_dev.txt" 2>&1 ) &
  wait $DBPID
  echo "RUNEND ct=$CT rc=$?"
done
echo "D1 SWEEP COMPLETE"
