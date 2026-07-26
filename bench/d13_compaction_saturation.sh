#!/bin/bash
# D13: does MORE compaction concurrency raise TOTAL device throughput now that writers are
# gated on compaction debt?
#
# OBJECTIVE IS AGGREGATE, NOT OPS/S. The device is saturated by the SUM -- fresh writes +
# compaction reads/writes + WAL -- and compaction is a first-class consumer of that
# bandwidth, not overhead. It is also the consumer that has been starved: inflight=1 for
# most of this session, and the drain moved only 71 MB/s of writes against a ~400 MB/s
# per-direction cap.
#
# WHY THIS IS A DIFFERENT QUESTION FROM D1. D1 swept compaction threads against SUSTAINABLE
# OPS/S and picked 4 (cores/2), which is now the auto default. But ops/s is a write-side
# metric: it rewards a configuration that lets writers run and penalises one that spends
# device bandwidth on merges, even though the merges are what permit the next writes. And D1
# ran BEFORE run-count admission control existed, so writers there could outrun compaction
# and the sweep partly measured how much debt each setting tolerated. With the gate in
# place, writers are held to what compaction sustains, so the optimum can move.
#
# MEASURES: total device MB/s (read+write, /proc/diskstats via devsample.sh) during the
# CHURN window, plus inflight-merge count now that the reporter prints it in-band. Ops/s is
# recorded but is NOT the objective here.
#
# Run counts are the CONSTRAINT: the gate must keep the worst tier under stop_mult x
# trigger. A config that raises aggregate by letting debt balloon has not won anything.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

for CT in 4 8; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  LOG=$SP/d13_ct${CT}.log
  echo "RUNSTART ct=$CT log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load 50000000 --churn-ops 60000000 --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads "$CT" --skip-verify > "$LOG" 2>&1 &
  DBPID=$!
  ( sleep 3; bash bench/devsample.sh "$DBPID" 2 "$SP/d13_ct${CT}_dev.csv" > "$SP/d13_ct${CT}_dev.txt" 2>&1 ) &
  wait $DBPID
  echo "RUNEND ct=$CT rc=$?"
done
echo "D13 COMPLETE"
