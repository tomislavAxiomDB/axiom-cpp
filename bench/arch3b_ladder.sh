#!/usr/bin/env bash
# Arch v2 phase 1 validation ladder, stages 2+3 (gate already running):
# 20M full-verify churn, then 100M A/B with device sampling.
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== LADDER 2/3: 20M full-verify churn ==="
./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
    > "$SP/arch3b_verify.log" 2>&1
echo "ladder2 exit=$?"
grep -aE "Churn test (PASSED|FAILED)" "$SP/arch3b_verify.log" | tail -1

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== LADDER 3/3: 100M A/B ==="
./build/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 --skip-verify \
    > "$SP/arch3b_100m.log" 2>&1 &
BPID=$!
sleep 3
DBPID=$(pgrep -x axiom-cpp | head -1)
nohup bench/devsample.sh "$DBPID" 5 "$SP/arch3b_100m.csv" > /dev/null 2>&1 &
wait "$BPID"
echo "ladder3 exit=$?"
grep -aE "Churn test (PASSED|FAILED)" "$SP/arch3b_100m.log" | tail -1
echo "ARCH1 LADDER DONE"
