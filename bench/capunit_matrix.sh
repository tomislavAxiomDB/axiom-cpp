#!/bin/bash
# cap x compaction-read-unit matrix, at the point where the two effects separate.
#
# MEASURED BASIS. fio sequential O_DIRECT reads at qd1 on this device:
#   64k 379.0 MiB/s/164.5us | 128k 396.5/314.9 | 256k 399.8/624.7
#   512k 399.3/1251.5 | 1M 399.7/2500.6 | 2M 399.8/5000.0
# Bandwidth saturates at 128 KiB; beyond that, request size buys ONLY queueing, and
# a foreground read waits behind it. Then at cap=1 (AXIOM_CMPRD_MAX=1):
#   unit   q0 reads/mean      q1 reads/mean     wtd mean  preads/s  merge    churn
#   1MiB   1,440,944/174.0us    248,703/732.9us   256.3us   22,931  35.33s  73.684s
#   128K   1,410,688/171.6us    721,038/292.3us   212.4us   28,448  43.36s  74.934s
#   256K   1,812,581/150.2us    502,693/382.0us   200.5us   29,872  40.54s  77.506s
#
# 256K is best on reads (-21.8% mean cost, +30.3% preads/s) but merges cost +14.7%.
# 128K is WORSE for merges than 256K (+22.7%) despite identical device bandwidth --
# because at cap=1 there is exactly ONE outstanding request, so the per-request CPU
# gap cannot be overlapped and shorter requests expose more of it (duty cycle 96% at
# 1MiB vs 76% at 128K).
#
# HYPOTHESIS UNDER TEST: cap>1 restores the duty cycle while a small unit keeps the
# head-of-line delay low. Worst-case head-of-line is roughly cap x unit, so cap2x128K
# equals cap1x256K on that axis but can overlap the CPU gap.
#   cap2 x 128K -> 256 KiB worst case, 1 request can be processed while 1 is in flight
#   cap4 x 128K -> 512 KiB worst case, more slack
#   cap2 x 256K -> 512 KiB worst case
#
# NOTE the wait condition names ONLY axiom-cpp/fio. An earlier version of this script
# waited on `pgrep -f "pg_driver"`, which appeared in its OWN command line, so it
# matched itself and waited forever. Never pattern-match a string this script contains.
set -u
cd /root/axiom-cpp

C=(--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace --load-threads 8
   --churn-threads 8 --get-threads 8 --flush-threads 8 --compaction-threads 2
   --fixed-run-size --memtable-mb 32 --report-every-s 1 --skip-verify)

run_arm() {
    local tag="$1"
    local cap="$2"
    local pg="$3"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  cap=$cap pages=$pg  $(date +%H:%M:%S)"
    AXIOM_CMPRD_MAX="$cap" AXIOM_CMP_READ_PAGES="$pg" AXIOM_PACE_MINSLEEP_US=0 \
        ./build/axiom-cpp "${C[@]}" > "bench/results/pg_${tag}.log" 2>&1
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}

run_arm c2p32 2 32
run_arm c4p32 4 32
run_arm c2p64 2 64
run_arm p64b  1 64      # repeat of the current best, LAST, as a drift control
echo "=== MATRIX COMPLETE"
