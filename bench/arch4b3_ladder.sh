#!/usr/bin/env bash
# Arch v2 4b CORRECTED (inline INSERT + offline REMOVE) validation.
# Lean gate: the risky interleaved-remove is reverted to the proven offline
# path; inline inserts already passed triple torture. One torture + bit-line
# + 20M full-verify churn + 100M A/B with device sampling. Serial throughout.
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== TORTURE ==="
./build/axiom-cpp --test-batch-torture > "$SP/arch4b3_torture1.log" 2>&1
echo "torture exit=$?"
grep -aE "torture done|failures" "$SP/arch4b3_torture1.log" | tail -1

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== BIT-LINE 20M ==="
./build/axiom-cpp --test-tiered-db --clear-data --get-threads 8 --num-insertions 20000000 \
    > "$SP/arch4b3_bitline.log" 2>&1
echo "bitline exit=$?"
grep -aE "PASSED|FAILED|false hits" "$SP/arch4b3_bitline.log" | tail -2

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== 20M FULL-VERIFY CHURN ==="
./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
    > "$SP/arch4b3_verify.log" 2>&1
echo "verify exit=$?"
grep -aE "Churn test (PASSED|FAILED)" "$SP/arch4b3_verify.log" | tail -1

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== 100M A/B ==="
./build/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 --skip-verify \
    > "$SP/arch4b3_100m.log" 2>&1 &
BPID=$!
sleep 3
DBPID=$(pgrep -x axiom-cpp | head -1)
nohup bench/devsample.sh "$DBPID" 5 "$SP/arch4b3_100m.csv" > /dev/null 2>&1 &
wait "$BPID"
echo "ab exit=$?"
grep -aE "Churn test (PASSED|FAILED)" "$SP/arch4b3_100m.log" | tail -1
echo "ARCH4B3 LADDER DONE"
