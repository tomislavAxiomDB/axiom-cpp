#!/bin/bash
# THE DISQUALIFYING RISK: AXIOM_SEP_NOHUF emits separator literals UNCOMPRESSED, so the
# separator stream grows. That stream lives in BucketMetadata IN MEMORY and on disk, and it
# is O(data) -- exactly the memory class the author forbids growing. space_amp from the
# --churn-ops 1 runs was 1.0 in every arm (no overwrites), so it measured nothing here.
# Measure the real thing: bytes on disk after an identical load, huf vs nohuf.
set -u
cd /root/axiom-cpp
for nh in 0 1; do
    while pgrep -x axiom-cpp >/dev/null; do sleep 3; done
    rm -rf build/test-data
    AXIOM_CHUNK_PAGES=128 AXIOM_SEP_NOHUF=$nh AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 \
      AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-tiered-db --clear-data --get-threads 8 \
      --num-insertions 5000000 > "bench/results/nhsz_${nh}.log" 2>&1
    rc=$?
    tot=$(du -sk build/test-data 2>/dev/null | cut -f1)
    sst=$(find build/test-data -name '*.sst' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    vpm=$(find build/test-data -name '*vpmeta*' -o -name '*.bmeta' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    trl=$(find build/test-data -name '*.trl' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    echo "nohuf=$nh rc=$rc total_KB=$tot sst_bytes=$sst meta_bytes=$vpm trl_bytes=$trl"
    grep -oE 'missing [0-9]+' "bench/results/nhsz_${nh}.log" | tail -1
done
echo "=== NOHUF SIZE DONE"
