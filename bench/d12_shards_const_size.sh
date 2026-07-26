#!/bin/bash
# D12: shard count at CONSTANT PER-SHARD SIZE.
#
# WHY THIS AND NOT D11. D11 varied shard count at a fixed TOTAL memtable budget, and the
# result was a net loss:
#     nm  churn phase          drain    sustainable
#      2  102.4s (585,760)     27.8s      460,705
#      4   71.7s (837,333)    142.4s      280,293   <- +43% churn, -39% sustainable
# The churn gain is real -- the CPU hunt found 24.64% of on-CPU time in
# pthread_rwlock_wrlock, 100% of it Database::Put -> Memtable::Put, and relieving it also
# cut put p99 by 37% and p99.9 by 54%. But at a fixed ~100MB total, 4 shards means ~25MB
# each instead of ~50MB, so flushes are half the size and twice as frequent, generating
# enough extra L0 runs to make the drain 5x longer. Lock relief paid for with compaction
# debt, at a bad exchange rate.
#
# So shard count only pays if the FLUSH UNIT stays constant. AdaptiveSetBytes() already
# supports this without a code change:
#     base     = num_memtables * max_memtable_size      <- scales WITH shard count
#     adaptive = sqrt(disk_bytes * 2MB)                  (~100MB at 50M keys)
#     return min(512MB, max(base, adaptive))
# Setting --memtable-mb 64 makes base = 128/256/512MB at nm = 2/4/8, all above adaptive
# and all within the 512MB ceiling, so per-shard size is pinned at 64MB throughout.
#
# nm=16 is deliberately NOT included: 16 x 64MB = 1GB would clamp to the 512MB
# author-set ceiling and silently revert to dividing a fixed budget, which is the exact
# confound this sweep exists to remove. Raising that ceiling is an author decision.
#
# EXPECTED, stated in advance so it can be wrong on the record: churn improves as in D11
# (lock relief), and the drain does NOT blow up (flush unit unchanged), so sustainable
# throughput rises rather than falling. A larger total should additionally absorb more
# overwrites in RAM before flushing, reducing write amplification -- watch dev_wr per op.
set -u
SP=/root/axiom-cpp/bench/results
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

for NM in 2 4 8; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
  LOG=$SP/d12_nm${NM}_mb64.log
  echo "RUNSTART nm=$NM per_shard=64MB total=$((NM*64))MB log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load 50000000 --churn-ops 60000000 --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --num-memtables "$NM" --memtable-mb 64 --skip-verify > "$LOG" 2>&1 &
  DBPID=$!
  ( sleep 3; bash bench/devsample.sh "$DBPID" 2 "$SP/d12_nm${NM}_dev.csv" > "$SP/d12_nm${NM}_dev.txt" 2>&1 ) &
  wait $DBPID
  echo "RUNEND nm=$NM rc=$?"
done
echo "D12 SWEEP COMPLETE"
