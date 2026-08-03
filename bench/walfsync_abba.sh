#!/bin/bash
# Does WAL group-fsync cause the light-window read deficit, or is it CPU contention?
#
# The two are indistinguishable by correlation (see the comment at the
# AXIOM_WAL_FSYNC_MS knob in src/database.cpp): wal-wr predicts both the read loss
# and the per-Get pread inflation, but wal-wr is also a proxy for a high write rate,
# and pread time includes post-completion runqueue delay. Only an intervention that
# holds bytes and CPU constant while changing cache-flush frequency can separate them.
#
# A = 5ms (shipped default)   B = 200ms (fsync effectively removed from the window)
# ABBA, not AB: device state moves churn ~7.5% between identical configs, so the
# linear drift component must cancel rather than alias onto the arm.
#
# CONFOUND, and it makes the test CONSERVATIVE: fewer fsyncs may raise write
# throughput, which raises CPU load, which works AGAINST reads. So if reads improve
# in B they improve despite that, and the fsync attribution is if anything understated.
# Every arm therefore reports w/s and cores alongside the read metrics.
set -u
cd /root/axiom-cpp

RES=bench/results
mkdir -p "$RES"

COMMON=(--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32 --report-every-s 1)

run_arm() {
    # Separate `local` statements on purpose: bash expands ALL words on a single
    # `local` line before assigning any of them, so referring to ${tag} in a later
    # assignment on the same line is an unbound variable under `set -u`.
    local tag="$1"
    local ms="$2"
    local log="$RES/walf_${tag}.log"
    # Serial only: never start an arm while anything else is on the device.
    while pgrep -x axiom-cpp > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  AXIOM_WAL_FSYNC_MS=$ms  $(date +%H:%M:%S)"
    AXIOM_WAL_FSYNC_MS="$ms" AXIOM_PACE_MINSLEEP_US=0 \
        ./build/axiom-cpp "${COMMON[@]}" > "$log" 2>&1
    echo "=== ARM $tag done rc=$? $(date +%H:%M:%S)"
}

run_arm a1 5
run_arm b1 200
run_arm b2 200
run_arm a2 5

echo "=== ABBA COMPLETE"
