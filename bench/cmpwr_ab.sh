#!/usr/bin/env bash
# COMPACTION WRITE CONCURRENCY A/B.
#
# WHY. Per-class accounting (15f9579) showed the merge output writer sitting at
# qd 0.2 and flush output at qd 0.2 -- a combined write depth of 0.4 against a
# device that wants ~40 -- while their per-op latency stayed healthy at 2.1-3.4ms
# for 1MB, about what 400 MiB/s implies. The writer was idle, not the device. One
# blocking write() holds exactly one request open, so concurrency is the only
# thing that can raise that depth.
#
# ONE BINARY. AXIOM_CMP_WRITE_THREADS=1 is byte-for-byte the historical path (one
# thread, sequential offsets), so arm A needs no separate build and no compile
# lands mid-measurement. pwrite with explicit offsets is what makes N threads
# safe: disjoint, non-overlapping ranges, and every file boundary already passes
# through Drain() before its fsync.
#
# CONFIG. The recorded baseline config, so cmp-wr/flu-wr queue depths and churn
# wall-clock are comparable with pace1 and the ft8/ft4/segs family.
#
# JUDGE ON, in order:
#   cmp-wr qd        must RISE from ~0.2 -- the whole point
#   churn wall-clock throughput; meanW is arithmetically fixed at fixed op count
#   get-rd latency   must NOT degrade; deeper background queue is how the read
#                    ring lost, so this is the guardrail, not an afterthought
#   both 20M sweeps  missing 0
set -u
cd /root/axiom-cpp || exit 1

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

for arm in A B; do
  case $arm in
    A) T=1; L=bench/results/cmpwr_A_t1.log ;;
    B) T=4; L=bench/results/cmpwr_B_t4.log ;;
  esac
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  echo "=== arm $arm: AXIOM_CMP_WRITE_THREADS=$T -> $L ==="
  AXIOM_CMP_WRITE_THREADS=$T ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "arm $arm exit=$?"
done

for L in bench/results/cmpwr_A_t1.log bench/results/cmpwr_B_t4.log; do
  echo "--- $(basename "$L")"
  s=$(grep -ao "\[[0-9.]* s\] POST-LOAD sweep" "$L" | grep -o "[0-9.]*" | head -1)
  c=$(grep -ao "\[[0-9.]* s\] churn done" "$L" | grep -o "[0-9.]*" | head -1)
  [ -n "$s" ] && [ -n "$c" ] && echo "    churn_wall=$(echo "$c - $s" | bc)s  ops/s=$(echo "scale=0; 60000000/($c - $s)" | bc)"
  grep -a "load done" "$L" | grep -oE "avg [0-9]+ puts/s" | sed 's/^/    load /'
  printf "    "; grep -ao "w/s=[0-9]* r/s=[0-9]* lat=[0-9.]*" "$L" | awk -F'[= ]' '
    {r+=$4; l+=$6; n++; if($6>ml)ml=$6}
    END{if(n)printf "meanR=%.0f meanLat=%.0fus worstLat=%.0fus windows=%d\n",r/n,l/n,ml,n}'
  printf "    bp="; grep -ao "bp=[0-9.]*ms/[0-9]*(avg[0-9.]*)" "$L" | tail -1
  echo "    per-class qd (mean over windows):"
  grep -ao "io\[[^]]*\]" "$L" | tr ' ' '\n' | grep -E "=.*MiB/s" | awk -F'[=/]' '
    # -F"[=/]" on "cmp-rd=193MiB/s/qd5.6/28632us" yields
    #   $1=cmp-rd $2=193MiB $3=s $4=qd5.6 $5=28632us -- qd is $4, NOT $3.
    {cls=$1; mib[cls]+=$2+0; g=$4; sub(/qd/,"",g); qd[cls]+=g+0; L=$5; sub(/us/,"",L); lat[cls]+=L+0; n[cls]++}
    END{for(c in n) printf "      %-7s %7.0f MiB/s  qd %5.2f  %8.0f us  (n=%d)\n", c, mib[c]/n[c], qd[c]/n[c], lat[c]/n[c], n[c]}' | sort
  grep -a "existence sweep\|POST-LOAD sweep:" "$L" | sed 's/^/    /'
done
