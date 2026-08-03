#!/bin/bash
# INSTRUMENTED vs UNINSTRUMENTED, same source, same flags.
#
# WHY. fio does 8-thread 4KiB O_DIRECT reads at 81us under 300MB/s of concurrent writes
# (98,003 iops). We do the same shape from the same 8 threads at 127.9us -- 47us/read
# that is ours. Every read number measured today came from the INSTRUMENTED build, whose
# own header puts the cost at ~19 shared-cache-line atomic RMWs and ~6 clock_gettime
# calls PER GET, and there is a recorded finding that instrumented builds are >=13.6%
# slower AND sit in a different bottleneck regime. Ship/no-ship is supposed to be decided
# on noinst. So the first question about the 47us is how much of it is the measurement.
#
# NOTE the noinst arm loses gseg/io[]/rdrq/sched -- they compile to nothing. r/s and w/s
# come from the benchmark's own counters, so those still report. That is the comparison.
#
# ABBA across BINARIES (inst, noinst, noinst, inst) so drift cancels.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local bin="$2"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data build-noinst/test-data
    echo "=== ARM $tag  ($bin)  $(date +%H:%M:%S)"
    AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      "$bin" --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/ni_${tag}.log" 2>&1
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}
run inst1   ./build/axiom-cpp
run noinst1 ./build-noinst/axiom-cpp
run noinst2 ./build-noinst/axiom-cpp
run inst2   ./build/axiom-cpp
echo "=== NOINST AB COMPLETE"
