#!/usr/bin/env bash
# MEMTABLE NEGATIVE-FILTER A/B.
#
# WHY. Measured, not guessed: a Get must probe every memtable of every live set
# because writers are pinned to sticky home shards, so a key can be in any shard.
# That was 1.47-2.03M shared rwlock acquisitions/s against 45-59k gets/s -- ~30
# locks per Get -- with 1.2-4.6% of them blocking. At ~10us per futex sleep/wake
# that is ~1.2 cores, matching the perf profile which put 18.4% of all CPU in
# locks and wakeups (pthread_rwlock_unlock 5.86%, try_to_wake_up 4.09%). CPU is
# the binding resource: 6.65 of 8 cores busy while the device sat at 60% of its
# measured simultaneous frontier. Allocator was NOT a factor -- no malloc symbol
# appears in the profile at all.
#
# Nearly every one of those probes is a MISS (a few hundred thousand recent keys
# out of 20M), so the fix is to not take the lock: one bit per key hash, set
# before insert, read with NO lock, clear bit proves absence.
#
# CORRECTNESS IS THE PRIMARY QUESTION, not speed. A false negative loses a key.
# Both arms therefore run FULL verification -- no --skip-verify -- and the gate is
# both 20M sweeps reporting missing 0 plus 0 forensic misses.
#
# ONE BINARY: AXIOM_MT_NEGFILTER=0 keeps setting bits but never claims absence,
# which is byte-for-byte the old behaviour, so arm A needs no separate build.
#
# JUDGE ON, in order:
#   1. missing 0 at BOTH sweeps, both arms          (correctness -- blocking)
#   2. mt-sh rate                                    should collapse ~10x
#   3. cores                                         should fall from ~6.6
#   4. churn wall-clock                              the actual payoff
#   5. get-rd latency                                must not regress
#   6. structure 11.329 b/e                          proves TRLMap untouched
set -u
cd /root/axiom-cpp || exit 1

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

for arm in A B; do
  case $arm in
    A) NF=0; L=bench/results/negf_A_off.log ;;
    B) NF=1; L=bench/results/negf_B_on.log ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: AXIOM_MT_NEGFILTER=$NF -> $L ==="
  AXIOM_MT_NEGFILTER=$NF ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm exit=$?"
done

for L in bench/results/negf_A_off.log bench/results/negf_B_on.log; do
  echo "--- $(basename "$L")"
  s=$(grep -ao "\[[0-9.]* s\] POST-LOAD sweep" "$L" | grep -o "[0-9.]*" | head -1)
  c=$(grep -ao "\[[0-9.]* s\] churn done" "$L" | grep -o "[0-9.]*" | head -1)
  [ -n "$s" ] && [ -n "$c" ] && echo "    churn_wall=$(echo "$c - $s" | bc)s ops/s=$(echo "scale=0; 60000000/($c - $s)" | bc)"
  grep -a "load done" "$L" | grep -oE "avg [0-9]+ puts/s" | sed 's/^/    load /'
  printf "    "; grep -ao "w/s=[0-9]* r/s=[0-9]* lat=[0-9.]*" "$L" | awk -F'[= ]' '
    {r+=$4; l+=$6; n++; if($6>ml)ml=$6}
    END{if(n)printf "meanR=%.0f meanLat=%.0fus worst=%.0fus windows=%d\n",r/n,l/n,ml,n}'
  printf "    cpu/lock means: "; grep -ao "cpu\[[^]]*\]" "$L" | awk '
    {for(i=1;i<=NF;i++){
       if($i ~ /^cores=/){split($i,a,"="); co+=a[2]; n++}
       if($i ~ /^mt-sh=/){split($i,b,"[=%]"); shp+=b[2]; sub(/.*of/,"",$i); sub(/\/s/,"",$i); shr+=$i; m++}
       if($i ~ /^mt-ex=/){split($i,d,"[=%]"); exp1+=d[2]; sub(/.*of/,"",$i); sub(/\/s/,"",$i); exr+=$i; k++}}}
    END{if(n)printf "cores=%.2f ", co/n; if(m)printf "mt-sh=%.2f%%of%.0f/s ", shp/m, shr/m; if(k)printf "mt-ex=%.2f%%of%.0f/s", exp1/k, exr/k; print ""}'
  grep -ao "PER ENTRY: entry buffers [0-9.]*" "$L" | sed 's/^/    /'
  grep -a "existence sweep\|POST-LOAD sweep:\|FORENSIC" "$L" | sed 's/^/    /'
done
