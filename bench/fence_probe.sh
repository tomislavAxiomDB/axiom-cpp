#!/bin/bash
# WHICH PART of fence resolution costs the ~23% of at-rest reader CPU?
# find_candidate_page decompresses a chunk's separator stream then LINEARLY walks it.
# Three separable costs with unrelated fixes:
#   miss -> real zstd (HUF table build dominates a few-KB stream; reused DCtx cannot help)
#   hit  -> compressed-blob memcmp + a FULL COPY of the decompressed stream per Get
#   walk -> DecodeVarint + memcmp per separator, averaging half the chunk
# fence[calls/get hit% seps/call linear] now reports all three per second.
set -u
cd /root/axiom-cpp
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 2000000 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 > bench/results/fence.log 2>&1
echo "=== RUN rc=$? $(date +%H:%M:%S)"
