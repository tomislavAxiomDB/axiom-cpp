#!/usr/bin/env bash
# Loop the fast route-loss hunter until it catches a victim (or N attempts).
set -u
cd /root/axiom-cpp || exit 1
N=${1:-8}
for i in $(seq 1 "$N"); do
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 1 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 --hunt-routes \
      > bench/results/gb16_hunt_${i}.log 2>&1
  rc=$?
  line=$(grep -aE "HUNT routes:|HUNT gets:" bench/results/gb16_hunt_${i}.log | tail -1)
  echo "attempt $i rc=$rc | $line"
  if [ "$rc" -eq 1 ]; then
    echo "=== HIT on attempt $i ==="
    grep -aE "ROUTELOSS|VICTIM|HUNT " bench/results/gb16_hunt_${i}.log | head -20
    break
  fi
done
echo "GB HUNT DONE"
