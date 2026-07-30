#!/usr/bin/env bash
# RE-TEST THE NEGATIVE FILTER IN THE POST-PACING-FIX REGIME.
#
# WHY THIS IS NOT A REPEAT. The filter was rejected earlier on this record:
#   shared memtable locks 1.64M/s -> 151k/s (10.9x), reads 249 -> 290 MiB/s,
#   get latency 250 -> 186us  ... PAID FOR WITH  writes 245 -> 177 MiB/s and
#   churn 62.683 -> 85.499s.
# That write cost was reader-vs-writer contention on the memtable rwlock
# (memtable.h: writers are sticky per shard, but a key can land in ANY shard, so
# every Get must probe all of them, taking shared locks against exclusive
# inserts at ~1.2M/s). It was measured while admission control was capping
# writers near num_writers/54us via the pacing-sleep granularity bug -- i.e. the
# writers it was "stealing" from were parked in nanosleep, not doing work. With
# the carry fix in, writers actually contend for the lock, so the trade has a
# different shape and the old verdict does not transfer.
#
# ONE BINARY, arms differ only by env, back to back.
#
# JUDGE ON, together:
#   churn_wall / ops/s   -- the write side it was rejected for
#   meanR / meanLat      -- the read side it was adopted for
#   mt-sh contention     -- the mechanism it targets
#   maxT0 + space amp    -- no deferred debt
#   both 20M sweeps + FORENSIC -- it is lock-free code on the READ path
#
# NOTE: run this only AFTER the pacing carry is committed, and set PACE_ENV
# below to whichever form shipped, so both arms sit in the new regime.
set -u
cd /root/axiom-cpp || exit 1

PACE_ENV="${PACE_ENV:-AXIOM_PACE_COMPENSATE=1}"
COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

for arm in A B; do
  case $arm in
    A) NF=0 ; L=bench/results/nfrequal_A_off.log ;;
    B) NF=1 ; L=bench/results/nfrequal_B_on.log  ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: AXIOM_MT_NEGFILTER=$NF ($PACE_ENV) -> $L ===" >> bench/results/nfrequal_driver.log
  env $PACE_ENV AXIOM_MT_NEGFILTER=$NF ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm (negfilter=$NF) exit=$?" >> bench/results/nfrequal_driver.log
done
echo ALLDONE >> bench/results/nfrequal_driver.log
