#!/bin/bash
# D5: device truth vs process accounting, sampled from OUTSIDE the process.
#
# Every MiB/s figure quoted in this project so far came from /proc/PID/io deltas, which
# count only what the process itself issued. They exclude filesystem journal commits,
# inode and extent metadata, and directory updates -- real device traffic we have never
# once attributed. This samples BOTH and reports the gap.
#
# It also samples what we have only ever inferred: in-flight requests (queue depth) and
# device busy time. If the volume were genuinely saturated, utilisation sits near 100%
# with a deep queue. If utilisation is high but the queue is shallow, we are
# latency-bound rather than bandwidth-bound; if utilisation itself is low, the
# bottleneck is upstream of the device entirely and no IO shaping will help.
#
# usage: devsample.sh [pid] [interval_s] [outfile]     (pid defaults to axiom-cpp)
set -u
PID=${1:-$(pgrep -x axiom-cpp | head -1)}
IVL=${2:-1}
OUT=${3:-/root/axiom-cpp/bench/results/devsample.csv}
DEV=$(basename "$(findmnt -no SOURCE --target /root/axiom-cpp/build)" | sed 's/[0-9]*$//')
mkdir -p "$(dirname "$OUT")"
[ -z "$PID" ] && { echo "no pid"; exit 1; }

echo "sampling dev=$DEV pid=$PID every ${IVL}s -> $OUT"
echo "t,dev_rd_MBps,dev_wr_MBps,proc_rd_MBps,proc_wr_MBps,fs_overhead_wr_pct,qdepth,util_pct" > "$OUT"

rd(){ awk -v d="$DEV" '$3==d{print $6, $10, $12, $13}' /proc/diskstats; }   # sec_rd sec_wr inflight ms_io
pr(){ awk '/^read_bytes:/{r=$2} /^write_bytes:/{w=$2} END{print r+0, w+0}' /proc/$PID/io 2>/dev/null; }

read -r s_rd0 s_wr0 _ ms0 < <(rd); read -r p_rd0 p_wr0 < <(pr)
t=0
while kill -0 "$PID" 2>/dev/null; do
  sleep "$IVL"
  read -r s_rd1 s_wr1 inflight ms1 < <(rd); read -r p_rd1 p_wr1 < <(pr)
  [ -z "${p_wr1:-}" ] && break
  t=$((t+IVL))
  awk -v t=$t -v ivl=$IVL \
      -v drd=$(( (s_rd1-s_rd0)*512 )) -v dwr=$(( (s_wr1-s_wr0)*512 )) \
      -v prd=$(( p_rd1-p_rd0 ))       -v pwr=$(( p_wr1-p_wr0 )) \
      -v q=$inflight -v busy=$(( ms1-ms0 )) 'BEGIN{
        dv=drd/ivl/1e6; dw=dwr/ivl/1e6; pv=prd/ivl/1e6; pw=pwr/ivl/1e6;
        ov = (dw>0)? 100*(dw-pw)/dw : 0;
        printf "%d,%.1f,%.1f,%.1f,%.1f,%.1f,%s,%.1f\n", t,dv,dw,pv,pw,ov,q,busy/(10*ivl) }' >> "$OUT"
  s_rd0=$s_rd1; s_wr0=$s_wr1; ms0=$ms1; p_rd0=$p_rd1; p_wr0=$p_wr1
done

echo "=== summary (medians over $(( $(wc -l < "$OUT") - 1 )) samples) ==="
awk -F, 'NR>1{for(i=2;i<=8;i++)v[i][++n[i]]=$i}
 END{ split("dev_rd_MBps dev_wr_MBps proc_rd_MBps proc_wr_MBps fs_overhead_wr_pct qdepth util_pct",lbl," ");
      for(i=2;i<=8;i++){c=n[i]; if(!c)continue; # median
        for(a=1;a<c;a++)for(b=a+1;b<=c;b++)if(v[i][a]+0>v[i][b]+0){x=v[i][a];v[i][a]=v[i][b];v[i][b]=x}
        printf "  %-20s %8.1f\n", lbl[i-1], v[i][int((c+1)/2)]+0 } }' "$OUT"
