#!/usr/bin/env bash
# Dual-signal hunt: in-memory route sweep AND full 20M Get sweep, per-victim
# route candidates + MAPSCAN. ~4.5 min/attempt, proven detection power.
set -u
cd /root/axiom-cpp || exit 1
N=${1:-10}
for i in $(seq 1 "$N"); do
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 1 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 --hunt-routes \
      > bench/results/gb17_hunt2_${i}.log 2>&1
  rc=$?
  echo "attempt $i rc=$rc | $(grep -a 'HUNT:' bench/results/gb17_hunt2_${i}.log | tail -1) | $(grep -a 'HUNT gets:' bench/results/gb17_hunt2_${i}.log | tail -1)"
  if [ "$rc" -eq 1 ]; then
    echo "=== HIT on attempt $i ==="
    grep -aE "ROUTELOSS|VICTIM" bench/results/gb17_hunt2_${i}.log | head -25
    break
  fi
done
echo "GB HUNT2 DONE"
