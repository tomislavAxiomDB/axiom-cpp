#!/bin/bash
# Did removing active_set_mutex_ from Get actually help, and where?
#
# WHAT THIS CHANGE DOES: Get used to take active_set_mutex_ EXCLUSIVELY once per Get for
# a pointer load plus a refcount bump. It now announces the set in a per-reader hazard
# slot, validates against the published pointer, takes the refcount, and clears the slot
# -- the same mechanism c1ba5eb proved on the Put path (+19.6% churn). RocksDB documents
# this exact bottleneck: per-read referencing of the memtable list "stopped RocksDB from
# scaling read throughput beyond 8 cores", and this bench runs 8 readers.
#
# WHERE TO LOOK, and it is NOT mean r/s. fqmx (the segment that times ONLY the set-list
# lock acquisitions) was 1.0-2.1us of a Get's mean -- small -- but owned an 82ms max. The
# prior shared_lock attempt regressed 6.4% AND blew per-window spread from 5% to 59%, so
# spread is a first-class metric here, not a footnote. Expect: fqmx mean down, fqmx max
# down, window spread down or flat, mean r/s roughly unchanged.
#
# There is no env flag for this one -- it is a code change, so the arms are two BINARIES.
# This script measures the CURRENT binary; compare against the recorded pre-change
# numbers in the message log / bench/results/nf_off1.log (mutex version, filter off) and
# bench/results/nf_verify.log (mutex version, filter on).
set -u
cd /root/axiom-cpp
for tag in a b; do
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== RSLOT $tag  $(date +%H:%M:%S)"
    AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/rslot_${tag}.log" 2>&1
    echo "=== RSLOT $tag done $(date +%H:%M:%S)"
done
echo "=== RSLOT AB COMPLETE"
