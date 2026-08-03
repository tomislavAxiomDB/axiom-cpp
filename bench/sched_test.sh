#!/bin/bash
# I/O SCHEDULER SWEEP at 24 reader threads.
#
# WHY none FIRST: kyber throttles dispatch depth to hit latency targets (read_lat_nsec=2ms,
# write_lat_nsec=10ms). But we now know the device knee needs ~16 outstanding requests and
# 24 reader threads sustain qd 20.31 -- so a scheduler that CAPS depth may be actively
# fighting the thing that just bought us +84% reads. 'none' removes the scheduler entirely
# and submits straight to the 8 hardware queues.
#
# WHY mq-deadline IS HERE TOO: it is the prerequisite for the ioprio work (kyber ignores I/O
# priority; mq-deadline honours it on kernel >=5.17). Measuring it STANDALONE now means a
# later ioprio result can be attributed to ioprio rather than to the scheduler swap. Without
# this arm the two changes are confounded.
#
# An earlier scheduler comparison used FIO and found kyber/none/mq-deadline inseparable from
# noise -- but that was fio's shape at 8 threads, not axiom at 24 with real compaction.
set -u
cd /root/axiom-cpp
DEV=vda
ORIG=$(sed -E 's/.*\[([a-z-]+)\].*/\1/' /sys/block/$DEV/queue/scheduler)
restore() { echo "$ORIG" > /sys/block/$DEV/queue/scheduler 2>/dev/null; }
# no restore trap: none is the setting we want to keep
while ps -eo comm | grep -qxE 'axiom-cpp|fio|rocks_churn'; do sleep 15; done
arm() {
    local s="$1"
    local tag="$2"
    echo "$s" > /sys/block/$DEV/queue/scheduler 2>/dev/null
    local now=$(sed -E 's/.*\[([a-z-]+)\].*/\1/' /sys/block/$DEV/queue/scheduler)
    [ "$now" != "$s" ] && { echo "=== ARM $tag SKIPPED: could not set $s (is $now)"; return; }
    rm -rf build/churn-data
    echo "=== ARM $tag sched=$now $(date +%H:%M:%S)"
    AXIOM_TRLMAP_VALIDATE=1 ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 24 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/sched_${tag}.log" 2>&1
    local rc=$?
    echo "=== ARM $tag rc=$rc $(date +%H:%M:%S)"
    if [ "$rc" -ne 0 ]; then
        echo "--- ARM $tag CRASHED, forensics:"
        grep -E 'STRUCTURE VIOLATION|FATAL' "bench/results/sched_${tag}.log" | head -4
        cp -f build-noinst/axiom-cpp "bench/results/axiom-repro-${tag}.bin"
    fi
}
arm none        none         # FIRST: this is the arm that reproduced the skew
arm kyber       kyber_a      # control
arm mq-deadline mqdl
arm none        none_b       # repeat none: crash reproducibility + drift control
echo "=== SCHED DONE (restored $(cat /sys/block/$DEV/queue/scheduler))"
