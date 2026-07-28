#!/usr/bin/env bash
# D17: bits/entry and FPR vs scale — does the 13.08 b/entry reading at 100M settle?
#
# PREDICTION UNDER TEST (author's model, 2026-07-27): per-entry cost is FLAT with
# scale at equal fill. K_target growth is absorbed by bsp (position bits, free per
# entry) with lookahead width constant; the 10.35 -> 13.08 rise at 100M was measured
# right after the 4th-level cascade, i.e. at the WORST point of the fill cycle
# (slot-sized chunk tables over few entries). If the model is right, 120/150/200M
# measured after equal churn settle back toward ~10.5-11 b/entry with FPR ~5%.
# If bits/entry keeps CLIMBING with scale at settled fill, the governor is
# provisioning from the wrong population (#59) and this sweep is its evidence.
#
# Serial by contract: one run at a time, pgrep-gated. Device sampler on the 200M leg.
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

for N in 120000000 150000000 200000000; do
  M=$((N / 1000000))
  while pgrep -x axiom-cpp >/dev/null; do sleep 10; done
  echo "=== D17 leg ${M}M: load ${N} + churn ${N} fixed-keyspace ==="
  nohup ./build/axiom-cpp --test-churn --load "$N" --churn-ops "$N" --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 --skip-verify \
      > "$SP/d17_${M}m.log" 2>&1 &
  BPID=$!
  if [ "$M" = "200" ]; then
    sleep 3
    nohup bench/devsample.sh "$BPID" 5 "$SP/d17_200m.csv" > "$SP/d17_devsample.log" 2>&1 &
  fi
  wait "$BPID"
  echo "leg ${M}M exit=$?"
  grep -aE "PASSED|FAILED" "$SP/d17_${M}m.log" | tail -1
done

echo "=== D17 SUMMARY ==="
for M in 120 150 200; do
  echo "-- ${M}M"
  grep -a "memory (per ENTRY" "$SP/d17_${M}m.log" | tail -1
  grep -a "negative FPR (under churn)" "$SP/d17_${M}m.log"
  grep -a "TRLMap PROPER" "$SP/d17_${M}m.log" | tail -1
done
echo "D17 DONE"
