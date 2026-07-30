#!/usr/bin/env bash
# Discriminate destroyed-vs-misplaced route entries. Per missing key, MAPSCAN
# reports the home chunk/slot under each level's live geometry:
#   HOME       -> entry is where reads look (read-path fault)
#   HOME-NOLA  -> entry present, stored lookahead mismatched (repack/width fault)
#   ELSEWHERE  -> entry in the home chunk but a different slot (misplacement)
#   (nothing)  -> absent from the home chunk (destroyed, or moved chunks)
set -u
cd /root/axiom-cpp || exit 1
for i in 1 2 3 4; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  echo "=== RUN $i ==="
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      > bench/results/gb15_map_${i}.log 2>&1
  echo "run$i exit=$?"
  grep -aE "POST-LOAD sweep:|MAPSCAN|REPROBE|at-rest existence|FATAL|Churn test" \
      bench/results/gb15_map_${i}.log | head -40
  if grep -qa "MAPSCAN" bench/results/gb15_map_${i}.log; then
    echo "HIT on run $i -- stopping"; break
  fi
done
echo "GB MAP DONE"
