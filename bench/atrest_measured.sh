#!/bin/bash
# The at-rest read path, MEASURED rather than inferred. include/sweep_report.h now emits
# per-second gseg/io[] metrics during both sweep phases, including reads/Get -- the number
# that made the earlier Gets/s-vs-fio-reads/s comparison a population mismatch and let two
# intervals read >100% of the device ceiling.
set -u
cd /root/axiom-cpp
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
rm -rf build/test-data
AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
  ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 1 \
  --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
  --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
  --report-every-s 1 > bench/results/atrest2.log 2>&1
echo "=== RUN rc=$? $(date +%H:%M:%S)"
