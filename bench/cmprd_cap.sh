#!/bin/bash
# Cap concurrent compaction reads (AXIOM_CMPRD_MAX). Measured basis:
#
#   fio 1MiB seq O_DIRECT reads:  qd1 399.6  qd2 399.7  qd4 399.9  qd8 400.2 MiB/s
#     -> depth buys compaction 0.15% of bandwidth and nothing else; latency scales
#        exactly linearly (2501 -> 19983us mean), i.e. pure queueing.
#   getrd-vs-cmpq (foreground read latency by compaction depth at issue):
#     q0 155.6us (95.6% of reads) | q1 1004.3 (6.5x) | q3 2604.6 (16.7x) | q7 9436.7 (60.7x)
#     -> 4.41% of foreground reads face any compaction pressure and consume 38.9%
#        of all foreground read device time.
#
# HYPOTHESIS: capping depth costs compaction ~nothing and moves the q>=2 reads
# (54,486 reads, 143.1s of 425.2s) down to q1, recovering ~21% of read time.
#
# THIS IS A REALLOCATION, so churn ops/s alone can read as a regression. Watch:
#   - the getrd-vs-cmpq histogram (should collapse toward q0/q1)
#   - light-window r/s and per-Get pread
#   - MERGE DURATIONS (total=) and w/s: if merges are not purely bandwidth-bound,
#     the cap will lengthen them and writes will pay for the read gain
#   - space amp: deferred compaction debt would show up here
#
# Bracketed: cap0 first AND last, so drift (churn moves ~7.5% between identical
# configs) is visible rather than silently attributed to the cap.
set -u
cd /root/axiom-cpp
RES=bench/results

COMMON=(--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32 --report-every-s 1)

run_arm() {
    local tag="$1"
    local cap="$2"
    local log="$RES/cap_${tag}.log"
    while pgrep -x axiom-cpp > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  AXIOM_CMPRD_MAX=$cap  $(date +%H:%M:%S)"
    if [ "$cap" = "0" ]; then
        AXIOM_PACE_MINSLEEP_US=0 ./build/axiom-cpp "${COMMON[@]}" > "$log" 2>&1
    else
        AXIOM_CMPRD_MAX="$cap" AXIOM_PACE_MINSLEEP_US=0 \
            ./build/axiom-cpp "${COMMON[@]}" > "$log" 2>&1
    fi
    echo "=== ARM $tag done rc=$? $(date +%H:%M:%S)"
}

run_arm off1 0
run_arm cap1 1
run_arm cap2 2
run_arm off2 0
echo "=== CAP SWEEP COMPLETE"
