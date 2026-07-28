#!/usr/bin/env bash
# D18: merge partitioning as the compaction-bandwidth actuator (#58), at the current
# performance tier (graded K_t + ramp + 64MB sets). Supersedes the stale d14 grid.
#
# OBJECTIVE: aggregate device MB/s and churn ops/s. Every scale tested so far idles
# ~a third of the device (55-57% util) while merges run single-worker; partitioning
# a merge across P workers is the one axis that adds bandwidth to a SINGLE merge,
# since one-merge-per-source-tier bounds concurrency to the 2-3 tiers that qualify.
#
# GUARDS (regression = the leg is disqualified, not a trade-off):
#   miss=0 in every window, negative FPR ~5%, bits/entry in its fill-cycle band,
#   zero "retrying unpartitioned" lines (that fallback disengages partitioning).
#
# ORDER: P1 anchors BOTH ends (box drifts ~20% monotonically; ABBA discipline).
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

leg() {
  local NAME=$1 CT=$2 P=$3
  while pgrep -x axiom-cpp >/dev/null; do sleep 10; done
  echo "=== D18 leg $NAME (compaction-threads=$CT merge-partitions=$P) ==="
  nohup ./build/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 20 --compaction-threads "$CT" --fixed-run-size --memtable-mb 32 \
      --merge-partitions "$P" --skip-verify > "$SP/d18_${NAME}.log" 2>&1 &
  local BPID=$!
  sleep 3
  nohup bench/devsample.sh "$BPID" 5 "$SP/d18_${NAME}.csv" > /dev/null 2>&1 &
  wait "$BPID"
  echo "leg $NAME exit=$?"
  grep -aE "PASSED|FAILED" "$SP/d18_${NAME}.log" | tail -1
  grep -ac "retrying unpartitioned" "$SP/d18_${NAME}.log" | sed 's/^/retry-unpartitioned lines: /'
}

leg ct2_p1_a 2 1
leg ct2_p2   2 2
leg ct2_p4   2 4
leg ct4_p2   4 2
leg ct2_p1_b 2 1

echo "=== D18 SUMMARY ==="
for NAME in ct2_p1_a ct2_p2 ct2_p4 ct4_p2 ct2_p1_b; do
  echo "-- $NAME"
  grep -aoE "\[[0-9.]+ s\] post-load drain quiesced|\[[0-9.]+ s\] churn done" "$SP/d18_${NAME}.log"
  grep -a "negative FPR (under churn)" "$SP/d18_${NAME}.log"
  grep -a "memory (per ENTRY" "$SP/d18_${NAME}.log" | tail -1
done
echo "D18 DONE"
