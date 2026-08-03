#!/bin/bash
# Corrected: --test-tiered-db writes to ./build/tiered-data, NOT build/test-data. The first
# size probe measured a path the test never touches and reported zeros for both arms.
# Measure per file class, because only the SEPARATOR stream should change: it lives in the
# metadata/bmeta files, so .sst bytes must be IDENTICAL and any delta must be in metadata.
set -u
cd /root/axiom-cpp
measure() {
    local tag="$1"
    local d=build/tiered-data
    local tot sst meta trl
    tot=$(du -sk "$d" 2>/dev/null | cut -f1)
    sst=$(find "$d" -name '*.sst' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    meta=$(find "$d" -type f ! -name '*.sst' ! -name '*.trl' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    trl=$(find "$d" -name '*.trl' -printf '%s\n' 2>/dev/null | awk '{s+=$1} END{print s+0}')
    echo "RESULT $tag total_KB=$tot sst=$sst meta=$meta trl=$trl"
}
# The currently-running arm is nohuf=1; wait for it and measure.
while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
measure nohuf=1
# Now the nohuf=0 arm.
AXIOM_CHUNK_PAGES=128 AXIOM_SEP_NOHUF=0 AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 \
  AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build/axiom-cpp --test-tiered-db --clear-data --get-threads 8 \
  --num-insertions 5000000 > bench/results/nhsz2_0.log 2>&1
echo "nohuf=0 rc=$?  $(grep -oE 'missing [0-9]+' bench/results/nhsz2_0.log | tail -1)"
measure nohuf=0
echo "=== SIZE DONE"
