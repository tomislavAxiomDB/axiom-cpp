#!/usr/bin/env bash
# 4f growing-bottom ladder, fail-fast: torture -> 20M full-verify churn
# (the config shape that exposed the first-cycle output-sizing hang) ->
# 100M churn with device sampling for measured WA.
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results

# Box IO policy: kyber + 200us read latency target (A/B'd 2026-07-29,
# bench/results/fio_sched: reads 50.6k->70.5k IOPS, p99 1499->453us,
# write bandwidth unchanged 394->413 MB/s vs 'none'). Resets on reboot.
if grep -q kyber /sys/block/vda/queue/scheduler 2>/dev/null; then
  echo kyber > /sys/block/vda/queue/scheduler 2>/dev/null || true
  echo 200000 > /sys/block/vda/queue/iosched/read_lat_nsec 2>/dev/null || true
fi
echo "io sched: $(cat /sys/block/vda/queue/scheduler)"

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== TORTURE ==="
./build/axiom-cpp --test-batch-torture > "$SP/gb_torture.log" 2>&1
RC=$?
echo "torture exit=$RC"
grep -aE "torture done|failures" "$SP/gb_torture.log" | tail -1
if [ "$RC" -ne 0 ]; then echo "GB LADDER ABORT (torture)"; exit 1; fi

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== 20M FULL-VERIFY CHURN ==="
./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
    > "$SP/gb_verify20.log" 2>&1
RC=$?
echo "verify20 exit=$RC"
grep -aE "Churn test (PASSED|FAILED)" "$SP/gb_verify20.log" | tail -1
if [ "$RC" -ne 0 ]; then echo "GB LADDER ABORT (verify20)"; exit 1; fi

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== 100M ==="
./build/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 --skip-verify \
    > "$SP/gb_100m.log" 2>&1 &
BPID=$!
sleep 3
DBPID=$(pgrep -x axiom-cpp | head -1)
nohup bench/devsample.sh "$DBPID" 5 "$SP/gb_100m.csv" > /dev/null 2>&1 &
wait "$BPID"
RC=$?
echo "100m exit=$RC"
grep -aE "Churn test (PASSED|FAILED)" "$SP/gb_100m.log" | tail -1
echo "GB LADDER DONE"
