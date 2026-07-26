#!/bin/bash
# D14: merge partitions 1/2/4 -- compaction concurrency WITHIN a merge.
#
# WHY, and why it is not the D13 question. D13 raised compaction THREADS. Instrumenting the
# churn phase (CompactionStateString now prints in-band) showed inflight averaging 2.5 of 4
# threads: threads are not the constraint, because a thread can only claim a tier that is
# at/above its merge trigger, and only 2-3 tiers qualify at any moment. Adding threads gives
# them nothing to claim.
#
# merge_partitions is the other axis and it has been 1 -- in BOTH the library
# (database.h:142) and the harness (main.cpp:3732) -- so every merge in this project's
# history has been single-worker. database.h describes it as "P-way partitioned merges: each
# merge splits its key range across P concurrent workers writing one output run", which is
# precisely the concurrency that applies when few tiers qualify.
#
# OBJECTIVE is aggregate device MB/s (writes + compaction reads/writes + WAL) against the
# ~400 MB/s per-direction cap, NOT ops/s. Admission control now holds writers to what
# compaction sustains, so making compaction consume more bandwidth should raise BOTH the
# aggregate and the write rate. Baseline to beat, from D13 ct=4 with the gate:
#     dev_wr=339  dev_rd=292  TOTAL=631 MB/s  util=55%  qdepth=7.7  churn=855,529 ops/s
# (and, for reference, no-gate was TOTAL=565, so the gate itself already bought +12%.)
#
# CONSTRAINT: worst tier must stay under tier_runs_stop_mult x trigger. A config that raises
# aggregate by letting debt balloon has won nothing. Run counts are printed per window now.
#
# WATCH FOR: partitioned merges were implicated in past correctness work (the merge
# fence-seek and the "skip_leading_partial" straddler handling exist because a partition can
# open a mid-run sstable subset). Read amp and miss count must stay clean -- miss=0 and
# wasted-probes in the ~0.1 band -- or the partition count is exposing a real bug rather than
# buying throughput.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

for P in 1 2 4; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  LOG=$SP/d14_p${P}.log
  echo "RUNSTART p=$P log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load 50000000 --churn-ops 60000000 --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --merge-partitions "$P" --skip-verify > "$LOG" 2>&1 &
  DBPID=$!
  ( sleep 3; bash bench/devsample.sh "$DBPID" 2 "$SP/d14_p${P}_dev.csv" > "$SP/d14_p${P}_dev.txt" 2>&1 ) &
  wait $DBPID
  echo "RUNEND p=$P rc=$?"
done
echo "D14 COMPLETE"
