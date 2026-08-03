#!/bin/bash
# ROCKSDB READER-THREAD SWEEP -- fairness.
#
# axiom gained +84% reads going 8 -> 24 reader threads because 8 synchronous readers each
# spending ~27us off-device cannot generate the ~16 outstanding requests the device needs to
# reach its knee. RocksDB's Get is ALSO synchronous and blocking, so the identical argument
# applies to it. Comparing axiom-at-24 against RocksDB-at-8 would repeat exactly the class of
# asymmetry already caught twice tonight (168B vs 96B records, zstd vs no compression).
#
# Config held at RocksDB's best measured setup: Meta's published leveled config + O_DIRECT +
# unordered_write + 4KB blocks (= axiom's read unit) + no block cache. Baseline at 8 readers:
# 531,731 load / 373,345 churn-w / 28,391 churn-r / spamp 2.01.
#
# WATCH THE WRITE COLUMN. If reads rise only because writes fall, it is a frontier slide, not
# a lift -- the same test applied to axiom's sweep, where writes actually rose slightly.
set -u
cd /root/axiom-cpp
while ps -eo comm | grep -qxE 'axiom-cpp|fio|rocks_churn'; do sleep 15; done
bash bench/build_rocks.sh || { echo "BUILD FAILED"; exit 1; }
arm() {
    local n="$1"
    local filt="$2"
    local tag="rkt${n}_${filt}"
    local fflag=""
    [ "$filt" = "ribbon" ] && fflag="--ribbon"
    rm -rf build/rocks-churn
    echo "=== ARM $tag read-threads=$n $(date +%H:%M:%S)"
    ./build/rocks_churn --db /root/axiom-cpp/build/rocks-churn \
      --load 100000000 --churn-ops 100000000 --write-threads 8 --read-threads "$n" \
      --bg-jobs 10 --preset meta --direct 1 --no-block-cache --bloom-bits 11.4 \
      --compaction-readahead-kb 1024 --unordered --block-size-kb 4 $fflag \
      > "bench/results/${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
    grep -E '^CONFIG|^RESULT' "bench/results/${tag}.log"
}
# Threads first at bloom 11.4, then ribbon at the two most informative counts. Ribbon at
# 11.4 BLOOM-EQUIVALENT bits delivers the same FPR for ~8 actual bits, so it is a memory win
# at equal quality -- or read a lower FPR at equal memory. Either way it is RocksDB's
# advantage and it was untested.
# 24 FIRST: that is the count axiom's current frontier was measured at, so it is the arm that
# actually answers the head-to-head question. The rest fill in RocksDB's own thread curve,
# which matters because if rocks also gains substantially from 8 -> 24 then the earlier
# 1.5-2.6x ratio does not carry over -- 8 threads would have understated BOTH engines.
for n in 24 8 16 32; do arm "$n" bloom; done
for n in 24 8;       do arm "$n" ribbon; done
echo "=== ROCKS RTHREADS DONE"
