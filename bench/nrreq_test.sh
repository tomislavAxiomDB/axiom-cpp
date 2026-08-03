#!/bin/bash
# DOES BOUNDING THE BLOCK QUEUE PROTECT FOREGROUND READS FROM COMPACTION?
#
# MEASURED MECHANISM: per-window audit shows Gets take 134.9us when compaction is not
# reading and 1127.8us when it is -- 8.4x. Compaction issues 256K reads; with
# max_sectors_kb=128 each becomes two ~88us device requests. nr_requests=256 lets a deep
# pile form, and 12 x 88us = 1.06ms matches the observed 1127.8us almost exactly.
#
# Lowering nr_requests bounds how many compaction requests can sit ahead of an arriving 4K
# Get. Classic latency-vs-throughput trade: too low and compaction loses bandwidth, which
# would show up as LOWER w/s and HIGHER space amp. Report all three.
#
# NOTE what this canNOT fix: kyber already prioritises reads over writes (read_lat_nsec 2ms
# vs write 10ms), but compaction's fetches ARE reads, so no read-vs-write tuning touches
# this. Only ioprio (mq-deadline, kernel >=5.17) or a smaller compaction read unit can
# distinguish the two read classes. This tests the blunt instrument first.
set -u
cd /root/axiom-cpp
DEV=vda
ORIG=$(cat /sys/block/$DEV/queue/nr_requests)
restore() { echo "$ORIG" > /sys/block/$DEV/queue/nr_requests 2>/dev/null; }
trap restore EXIT
while ps -eo comm | grep -qxE 'axiom-cpp|fio|rocks_churn'; do sleep 15; done
arm() {
    local nr="$1"
    local tag="$2"
    echo "$nr" > /sys/block/$DEV/queue/nr_requests 2>/dev/null
    local actual=$(cat /sys/block/$DEV/queue/nr_requests)
    rm -rf build/churn-data
    echo "=== ARM $tag nr_requests=$actual (asked $nr) $(date +%H:%M:%S)"
    ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 24 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/nrq_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
# 24 reader threads throughout: that is the measured knee, so this tests the queue lever
# on top of the thread win rather than confounding the two.
arm "$ORIG" base256
arm 32       nr32
arm "$ORIG" base256b
echo "=== NRREQ DONE  (restored $(cat /sys/block/$DEV/queue/nr_requests))"
