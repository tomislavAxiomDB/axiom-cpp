#!/usr/bin/env bash
# Fast validation: 20M full-verify churn + 100M with devsample (no torture).
set -u
cd /root/axiom-cpp || exit 1
SP=bench/results
echo kyber > /sys/block/vda/queue/scheduler 2>/dev/null || true
echo 200000 > /sys/block/vda/queue/iosched/read_lat_nsec 2>/dev/null || true
echo "io sched: $(cat /sys/block/vda/queue/scheduler)"
while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "=== 20M FULL-VERIFY CHURN ==="
./build/axiom-cpp --test-churn --load 20000000 --churn-ops 20000000 --fixed-keyspace \
    --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 20 \
    --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
    > "$SP/gb_verify20.log" 2>&1
RC=$?
echo "verify20 exit=$RC"
grep -aE "Churn test (PASSED|FAILED)" "$SP/gb_verify20.log" | tail -1
if [ "$RC" -ne 0 ]; then echo "GB FAST ABORT"; exit 1; fi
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
echo "GB FAST DONE"
