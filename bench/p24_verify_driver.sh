#!/usr/bin/env bash
# #58 correctness legs: P=2 then P=4, FULL verification (no --skip-verify).
# 20M load + 20M fixed-keyspace churn, current config (graded K_t, ramp, 64MB sets).
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

for P in 2 4; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  echo "=== P=${P} verified leg START ==="
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
      --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --merge-partitions "$P" > "$SP/p${P}_verify.log" 2>&1
  echo "=== P=${P} verified leg exit=$? ==="
  grep -aE "Churn test (PASSED|FAILED)" "$SP/p${P}_verify.log" | tail -1
  echo "P=${P} unpartitioned-retries: $(grep -ac 'retrying unpartitioned' "$SP/p${P}_verify.log")"
done
echo "P24 VERIFY DONE"
