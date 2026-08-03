#!/bin/bash
# KEY-SHARD SALVAGE: is the -68% write collapse contention DENSITY rather than
# key-hashing itself?
#
# ESTABLISHED: AXIOM_MT_KEYSHARD=1 validated the read mechanism completely --
# memtable probes -8.8x (1,659,027 -> 188,593/s), mem 8.53 -> 2.58us, reader runqueue
# wait -47%, get-rd +37%, r/s +14.7%, FORENSIC 0 and both sweeps clean at 20M. But
# writes fell 1,306,912 -> 421,861 puts/s (-68%) because routing by key removes each
# writer thread's sticky home shard, so all 8 writers bounce every shard's EXCLUSIVE
# rwlock (previously measured at ~50% of cycles in pthread_rwlock_wrlock, which is
# why sticky-home was introduced).
#
# HYPOTHESIS: 8 writers over 4 locks is the problem, not key-hashing. Spread them
# over 32 locks and contention drops ~8x while reads still probe exactly ONE shard
# per set. Seal-waste grows (fullest shard leads the mean by ~3σ: ~0.5% at 4 shards,
# ~1.6% at 32) which is cheap.
#
# TOTAL SET BYTES HELD CONSTANT at 128MB in every arm (4x32 == 32x4), because
# changing shard count and memory together would confound the result and could
# breach the memory bound.
set -u
cd /root/axiom-cpp
run() {
    local tag="$1"; local ks="$2"; local shards="$3"; local mb="$4"
    while pgrep -x axiom-cpp > /dev/null || pgrep -x fio > /dev/null; do sleep 3; done
    rm -rf build/test-data
    echo "=== ARM $tag  KEYSHARD=$ks shards=$shards memtable-mb=$mb (total $((shards*mb))MB)  $(date +%H:%M:%S)"
    AXIOM_MT_KEYSHARD="$ks" AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size \
      --num-memtables "$shards" --memtable-mb "$mb" \
      --report-every-s 1 --skip-verify > "bench/results/ks_${tag}.log" 2>&1
    echo "=== ARM $tag done $(date +%H:%M:%S)"
}
run base_s4   0  4 32      # default behaviour, 4 shards -- the reference
run ks_s4     1  4 32      # key-shard at 4 shards -- reproduces the -68%
run ks_s32    1 32  4      # key-shard at 32 shards -- the salvage
run base_s32  0 32  4      # is 32 shards good for the DEFAULT mode too?
echo "=== SALVAGE COMPLETE"
