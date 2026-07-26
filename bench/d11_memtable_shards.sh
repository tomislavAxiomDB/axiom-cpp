#!/bin/bash
# D11: memtable shard count, 2/4/8/16, at 8 churn writers.
#
# WHY. The CPU hunt found 24.64% of on-CPU time in pthread_rwlock_wrlock, and the
# callchain is 100% Database::Put -> Memtable::Put -> wrlock. Neither resource is
# saturated: device 48-52% utilised, cores 5.01 of 8 (63%). So the churn ceiling of
# ~510k ops/s is lock queueing, not disk and not cycles.
#
# The memtable is ALREADY sharded, and SelectMemtable() already pins each writer to a
# sticky home shard -- a previous pass measured ~50% of cycles in wrlock from cache-line
# bouncing when writers round-robined through every lock, and fixed that. What remains is
# plain queueing: main.cpp defaults the churn harness to num_memtables=2 while running 8
# writers, so 4 writers sit permanently on each shard's rwlock. Sticky homes stop the
# coherence traffic; they cannot stop four threads wanting the same exclusive lock.
#
# NOT A FREE WIN, which is why this is a sweep and not a patch: MemtableSet divides the
# adaptive set budget by the shard count (set_bytes / num_memtables), so more shards means
# smaller memtables, more frequent flushes, more sstables and more compaction work. The
# question is where lock relief stops paying for flush pressure.
#
# Compaction threads now auto-resolve (cores/2 = 4 here), so this measures the shard
# variable against the fixed default rather than against the old 1-thread pipeline.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

for NM in 2 4 8 16; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  LOG=$SP/d11_nm${NM}.log
  echo "RUNSTART nm=$NM log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load 50000000 --churn-ops 60000000 --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --num-memtables "$NM" --skip-verify > "$LOG" 2>&1 &
  DBPID=$!
  ( sleep 3; bash bench/devsample.sh "$DBPID" 2 "$SP/d11_nm${NM}_dev.csv" > "$SP/d11_nm${NM}_dev.txt" 2>&1 ) &
  wait $DBPID
  echo "RUNEND nm=$NM rc=$?"
done
echo "D11 SWEEP COMPLETE"
