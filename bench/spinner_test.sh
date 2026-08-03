#!/bin/bash
# DOES KEEPING CORES AWAKE BUY READS? A direct test of the halt/wake hypothesis.
#
# EVIDENCE SO FAR: during a churn run the box is 80.9% IDLE with steal=0, yet the process
# spends 47% of its runnable time on the runqueue (schedstat run 30,608ms / wait 27,602ms
# over 1.63M slices = 18.7us running, 16.9us waiting per slice). Cores are free but
# EXPENSIVE TO REACH: on a VM an idle vCPU halts, and waking it costs a VM exit plus a host
# scheduler round trip.
#
# COROBORATION: fio sync x8 qd1 measured 95,431 iops against 8 CPU hogs and 92,399 against
# 16 -- essentially unaffected by competition. That only makes sense if spinners keep cores
# OUT of idle, making wakeups cheap preemptions instead of VM exits, while CFS gives a
# just-unblocked thread immediate CPU because its vruntime is low.
#
# PREDICTION: adding pure CPU burn should RAISE axiom's read throughput, which is absurd
# under a contention model and expected under a halt/wake model. If reads fall instead, the
# hypothesis is wrong and this is ordinary CPU contention.
#
# Spinners are niced to +19 so they yield instantly to real work -- they exist only to keep
# cores out of the idle state, not to compete.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1" nspin="$2"
    rm -rf build/churn-data
    local pids=""
    if [ "$nspin" -gt 0 ]; then
        for i in $(seq 1 "$nspin"); do nice -n 19 bash -c 'while :; do :; done' & pids="$pids $!"; done
    fi
    echo "=== ARM $tag spinners=$nspin $(date +%H:%M:%S)"
    ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/spin_${tag}.log" 2>&1
    local rc=$?
    for p in $pids; do kill $p 2>/dev/null; done
    echo "=== ARM $tag rc=$rc $(date +%H:%M:%S)"
}
run nospin_a 0
run spin8    8
run nospin_b 0     # drift control bracketing the treatment
run spin4    4
echo "=== SPINNER TEST DONE"
