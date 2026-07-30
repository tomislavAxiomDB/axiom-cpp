#!/usr/bin/env bash
# DO THE TWO DE-SERIALIZATIONS COMPOSE?
#
# Two changes each freed capacity and each handed it to the OPPOSITE side:
#
#   shared-mutex Put path (committed, always on)
#     blocked acquisitions 346k/s -> 0.5-5.7k/s (73x), setmx 2.97 -> 0.17-0.58 thr
#     churn 62.683 -> 52.408s (+19.6% ops/s), load quiesce 20.2-21.1 -> 19.552s
#     COST: reads 38,456 -> 23,833/s, get latency 250 -> 365us
#
#   memtable negative filter (AXIOM_MT_NEGFILTER=1, default off)
#     shared memtable locks 1.64M/s -> 151k/s (10.9x), writer contention 5.8x less
#     reads 249 -> 290 MiB/s, get latency 250 -> 186us
#     COST: writes 245 -> 177 MiB/s, churn 62.683 -> 85.499s
#
# One pushes capacity to writes, the other to reads. If they compose, the pair
# should beat the shared-mutex-only result on READS without giving back the write
# gain -- because the filter's cost was reader-starvation-of-writers via lock
# contention, which the shared mutex has now removed as a mechanism. If instead
# they simply fight, the combination lands between the two and neither is free.
#
# ONE BINARY, arms differ only by env. Arm A is the already-measured
# shared-mutex-only configuration, re-run here so both arms sit on the same box
# back to back rather than being compared across hours of drift.
#
# JUDGE ON: churn_wall AND meanR/meanLat together -- the whole question is whether
# both axes can improve at once. Plus both 20M sweeps missing 0 and structure at
# 7.87716, since the filter is lock-free code on the read path.
set -u
cd /root/axiom-cpp || exit 1

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

for arm in A B; do
  case $arm in
    A) NF=0; L=bench/results/combo_A_shmx_only.log ;;
    B) NF=1; L=bench/results/combo_B_shmx_plus_nf.log ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: shared-mutex + AXIOM_MT_NEGFILTER=$NF -> $L ==="
  AXIOM_MT_NEGFILTER=$NF ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm exit=$?"
done

for L in bench/results/combo_A_shmx_only.log bench/results/combo_B_shmx_plus_nf.log; do
  echo "--- $(basename "$L")"
  s=$(grep -ao "\[[0-9.]* s\] POST-LOAD sweep" "$L" | grep -o "[0-9.]*" | head -1)
  c=$(grep -ao "\[[0-9.]* s\] churn done" "$L" | grep -o "[0-9.]*" | head -1)
  q=$(grep -ao "\[[0-9.]* s\] post-load drain quiesced" "$L" | grep -o "[0-9.]*" | head -1)
  [ -n "$s" ] && [ -n "$c" ] && echo "    churn_wall=$(echo "$c-$s"|bc)s ops/s=$(echo "scale=0; 60000000/($c-$s)"|bc)  quiesce=${q}s"
  grep -a "load done" "$L" | grep -oE "avg [0-9]+ puts/s" | sed 's/^/    load /'
  printf "    "; grep -ao "w/s=[0-9]* r/s=[0-9]* lat=[0-9.]*" "$L" | awk -F'[= ]' '
    {w+=$2;r+=$4;l+=$6;n++; if($6>ml)ml=$6}
    END{if(n)printf "meanW=%.0f meanR=%.0f meanLat=%.0fus worst=%.0fus n=%d\n",w/n,r/n,l/n,ml,n}'
  printf "    "; grep -ao "blk\[[^]]*\]" "$L" | awk '
    {for(i=1;i<=NF;i++){
       if($i ~ /^setmx=/){split($i,a,"[=t]"); sm+=a[2]; n++}
       if($i ~ /^bp=/){split($i,b,"="); bp+=b[2]; m++}}}
    END{if(n)printf "mean setmx=%.2fthr  mean bp=%.2fthr\n", sm/n, bp/m}'
  printf "    "; grep -ao "mt-sh=[0-9.]*%of[0-9]*" "$L" | awk -F'[=%]' '{s+=$2; sub(/.*of/,"",$0); r+=$0; n++} END{if(n)printf "mt-sh mean=%.2f%% of %.0f/s\n", s/n, r/n}'
  grep -ao "PER ENTRY: entry buffers [0-9.]*" "$L" | sed 's/^/    /'
  grep -a "existence sweep\|POST-LOAD sweep:\|FORENSIC" "$L" | sed 's/^/    /'
done
