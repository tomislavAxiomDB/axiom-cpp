#!/usr/bin/env bash
# Root-cause experiment: transient-vs-permanent (REPROBE) + route-invisibility
# (ZEROCAND) on 20M full-verify churn. 3 attempts at a ~40%-incidence race.
set -u
cd /root/axiom-cpp || exit 1
while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== BUILD ==="
if ! cmake --build build -j8 > bench/results/gb_root_build.log 2>&1; then
  echo "BUILD FAILED"; grep -E " error" bench/results/gb_root_build.log | head -5; exit 1
fi
echo "BUILD OK"
for i in 1 2 3; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  echo "=== RUN $i ==="
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      > bench/results/gb14_root_${i}.log 2>&1
  echo "run$i exit=$?"
  grep -aE "POST-LOAD sweep:|ZEROCAND|REPROBE|at-rest existence|FATAL|Churn test" \
      bench/results/gb14_root_${i}.log
done
echo "GB ROOT DONE"
