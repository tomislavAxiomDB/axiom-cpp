#!/bin/bash
# RE-TEST AXIOM_MT_NEGFILTER under CURRENT conditions.
#
# WHY IT DESERVES A RE-TEST. The recorded verdict (churn -12.6%, meanLat +41%) was
# earned when the filter's job was avoiding LOCK acquisition, and the header itself
# says the lock cost had already been removed by making the Put path take
# active_set_mutex_ shared -- so the filter was paying an XXH3 hash plus an atomic per
# Put to save nothing. Since then the memtable read path became LOCK-FREE (probe cost
# 43.4us -> 1.4us). What a clear bit now saves is a CACHE-MISSING PROBE, not a futex.
# Different cost model, so the old number does not transfer.
#
# WHAT IT SHOULD DO IF IT WORKS: cut `mem` (currently ~9.2us, the largest reducible
# CPU component of a Get) and mt-sh probes (~25/Get) by skipping shards a clear bit
# proves absent. Most Gets are NOT in any memtable, so most should skip everything.
# COST: an XXH3 hash + atomic fetch_or per Put, plus a hash + bitmap load per probe.
#
# MEMORY IS BOUNDED BY WRITE-BUFFER CAPACITY, NOT DB SIZE: NfInit sizes bits =
# max_size/8, i.e. ~12 bits per capacity-entry -> 512KB per 32MB memtable, ~4MB per
# set, ~24MB across live sets. Independent of the tree, so it stays outside the
# bits/entry accounting.
#
# ABBA: the effect may be small and this box drifts ~7.5% between identical configs.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local nf="$2"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  AXIOM_MT_NEGFILTER=$nf  $(date +%H:%M:%S)"
    AXIOM_MT_NEGFILTER="$nf" AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/nf_${tag}.log" 2>&1
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}
run off1 0
run on1  1
run on2  1
run off2 0
echo "=== NEGFILTER RETEST COMPLETE"
