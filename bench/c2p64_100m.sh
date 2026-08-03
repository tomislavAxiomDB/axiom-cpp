#!/bin/bash
# Confirm the cap2 x 256KiB recommendation at 100M, the scale used for headline
# numbers. 20M/60M is the iteration protocol; a default should not ship on it alone.
#
# At 20M/60M (weighted mean device time per foreground read, full cap x unit matrix):
#   p256  (cap1, 1MiB)  256.3us   merge 35.33s   churn 73.684s   <- today's default
#   c2p64 (cap2, 256K)  228.9us   merge 35.23s   churn 74.436s   -10.7% read, 0 cost
# Noise floor from a repeat arm: 2.4% read cost, 3.0% merge, 5.4% churn.
# c2p64 verified clean at 20M: both sweeps missing 0, FORENSIC 0, space amp 2.40843x,
# routing 11.4083 bits/entry (unchanged).
#
# ABBA so the linear drift component cancels rather than aliasing onto the arm --
# device state moves churn ~7.5% between identical configs on this box.
#
# Wait condition names ONLY axiom-cpp: never pattern-match a string this script
# contains (an earlier driver matched its own command line and waited forever).
set -u
cd /root/axiom-cpp

C=(--test-churn --load 100000000 --churn-ops 100000000 --fixed-keyspace
   --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
   --compaction-threads 2 --fixed-run-size --memtable-mb 32 --report-every-s 1
   --skip-verify)

run_arm() {
    local tag="$1"
    local cap="$2"
    local pg="$3"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 5; done
    rm -rf build/test-data
    echo "=== ARM $tag  cap=$cap pages=$pg  $(date +%H:%M:%S)"
    if [ "$cap" = "0" ]; then
        AXIOM_PACE_MINSLEEP_US=0 ./build/axiom-cpp "${C[@]}" \
            > "bench/results/m100_${tag}.log" 2>&1
    else
        AXIOM_CMPRD_MAX="$cap" AXIOM_CMP_READ_PAGES="$pg" AXIOM_PACE_MINSLEEP_US=0 \
            ./build/axiom-cpp "${C[@]}" > "bench/results/m100_${tag}.log" 2>&1
    fi
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}

run_arm base1 0 256      # cap off, 1 MiB = today's default
run_arm c2p64a 2 64
run_arm c2p64b 2 64
run_arm base2 0 256
echo "=== 100M ABBA COMPLETE"
