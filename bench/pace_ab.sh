#!/usr/bin/env bash
# PHASE 5 PACING A/B (e60e934).
#
# WHY A NEW CONFIG. At the recorded baseline config (8 writers, memtable-mb 32,
# 8 flush threads) admission control is essentially disengaged: bp max is
# 3.7-4.1ms across all four recorded runs against a 50ms STOP wait, so a fix to
# the pacing RATE has nothing to act on and pace1 came back neutral on all four
# means. To see the change at all, flush throughput has to sit BELOW what the
# writers produce, so pressure crosses 100 and the SLOWDOWN band engages:
# flush-threads 2 (was 8) and memtable-mb 8 (was 32) with 16 writers.
#
# WHY ONE BINARY. AXIOM_PACE_DECAY=0 restores the historical stale-EWMA
# behaviour, so both arms are the same build on the same box back to back. No
# compile lands in the middle of a paired measurement.
#
# ORDER. A (decay off) then B (decay on), STRICTLY SERIAL -- two concurrent runs
# invalidate the timing of both. Not ABBA: A is not a re-measurement of anything
# already recorded, it is the control for a config that has never been run.
set -u
cd /root/axiom-cpp || exit 1

COMMON="--test-churn --load 20000000 --churn-ops 40000000 --fixed-keyspace
        --load-threads 16 --churn-threads 16 --get-threads 8 --flush-threads 2
        --compaction-threads 2 --fixed-run-size --memtable-mb 8"

for arm in A B; do
  case $arm in
    A) DECAY=0; L=bench/results/paceab_A_off.log ;;
    B) DECAY=1; L=bench/results/paceab_B_on.log ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: AXIOM_PACE_DECAY=$DECAY -> $L ==="
  AXIOM_PACE_DECAY=$DECAY ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm exit=$?"
done

# Judge on: bp max (should FALL if hard stops are replaced by gentle pacing),
# bp count (should RISE), and churn-window spread (should NARROW). meanW/meanR
# are the guardrails -- pacing must not buy smoothness with throughput.
for L in bench/results/paceab_A_off.log bench/results/paceab_B_on.log; do
  printf "%-34s " "$(basename "$L")"
  grep -ao "w/s=[0-9]* r/s=[0-9]* lat=[0-9.]*" "$L" | awk -F'[= ]' '
    {w[n]=$2; r+=$4; l+=$6; wt+=$2; n++; if($6>ml)ml=$6}
    END{if(!n){print "no windows"; exit}
        m=wt/n; for(i=0;i<n;i++){d=w[i]-m; v+=d*d}
        printf "meanW=%.0f sdW=%.0f meanR=%.0f meanLat=%.0fus worst=%.0fus n=%d ", m, sqrt(v/n), r/n, l/n, ml, n}'
  grep -ao "bp=[0-9.]*ms/[0-9]*(avg[0-9.]*)" "$L" | tail -1
done
