#!/bin/bash
# PREREQUISITE, not an experiment: can this box still produce a reproducible baseline?
#
# Two identical off-arms three minutes apart gave w/s 964,993 vs 490,201 (2x) earlier,
# which invalidated a negfilter A/B in progress. Two causes have since been fixed, both
# harness defects of mine: probe threads spinning in yield() loops (~2.3 cores, cores
# 7.78 vs ~5.5) and the verifier's pacing charged per-thread instead of per-round
# (213,534 rounds where ~63,000 was configured; rate wandered 341-3,876/s).
#
# If these two arms do not agree, the box needs rest and NO A/B result from it is
# citable -- which is the standing instruction in project_axiom_bench_drift and the
# "fresh-box re-anchor" note in the handoff.
set -u
cd /root/axiom-cpp
for tag in a b; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== BASELINE $tag  $(date +%H:%M:%S)"
    AXIOM_MT_NEGFILTER=0 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/repro_${tag}.log" 2>&1
    echo "=== BASELINE $tag done $(date +%H:%M:%S)"
done
echo "=== REPRO CHECK COMPLETE"
