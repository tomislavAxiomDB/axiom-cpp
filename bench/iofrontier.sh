#!/usr/bin/env bash
# DEVICE READ/WRITE FRONTIER CALIBRATION.
#
# WHY. ScyllaDB's IO scheduler models a disk as roughly half-duplex:
#   Bx_read/Bx_max_read + Ox_write/Ox_max_write <= K
# so peak read and peak write are NOT simultaneously available, and pushing one
# down-regulates the other. Our own data fits that model and it explains three
# failed experiments: at merge time axiom already sits at ~1.485 in those
# normalized units, i.e. ON the frontier, so adding read depth (the prefetch
# ring) or write depth (4 writer threads) could only trade one class for another.
# Adding fio's ISOLATED maxima -- 401 MiB/s read and ~399 MiB/s write -- to claim
# "790 MiB/s available" was the mistake underneath all of it.
#
# WHAT. Trace the frontier at OUR workload shape: one rate-limited sequential
# 1MB writer (the merge output / flush shape) against 8 synchronous 4KB random
# readers (the Get shape). Sweep the write rate and record what read bandwidth
# and read latency survive. That gives the feasible curve and, with a read-latency
# budget, the K to run a token bucket at.
#
# Read latency is the binding constraint, not bandwidth: during merges axiom's
# get-rd goes 121us -> 344us, and a scheduler is only worth building if it can
# hold that down while keeping compaction fed.
set -u
DEV_FILE=/root/axiom-cpp/fio_frontier_test
SIZE=4G
DUR=15

echo "wMiBs_target  rMiBs  rIOPS  r_p50us  r_p99us  wMiBs_actual"
for WRATE in 0 50 100 150 200 250 300 350; do
  if [ "$WRATE" = "0" ]; then
    OUT=$(fio --name=r --filename=$DEV_FILE --size=$SIZE --rw=randread --bs=4k \
              --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 \
              --runtime=$DUR --time_based --group_reporting --output-format=json 2>/dev/null)
    WACT=0
  else
    OUT=$(fio --output-format=json \
              --name=r --filename=$DEV_FILE --size=$SIZE --rw=randread --bs=4k \
                --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 \
                --runtime=$DUR --time_based \
              --name=w --filename=$DEV_FILE --size=$SIZE --rw=write --bs=1M \
                --numjobs=1 --iodepth=4 --ioengine=libaio --direct=1 \
                --rate=${WRATE}m --runtime=$DUR --time_based 2>/dev/null)
    WACT=$(echo "$OUT" | python3 -c "
import sys,json
d=json.load(sys.stdin)
print(round(sum(j['write']['bw_bytes'] for j in d['jobs'])/1048576,0))" 2>/dev/null || echo "?")
  fi
  echo "$OUT" | python3 -c "
import sys,json
d=json.load(sys.stdin)
rb=sum(j['read']['bw_bytes'] for j in d['jobs'])/1048576
ri=sum(j['read']['iops'] for j in d['jobs'])
p50=p99=0
for j in d['jobs']:
    pc=j['read'].get('clat_ns',{}).get('percentile',{})
    if pc:
        p50=max(p50,pc.get('50.000000',0)/1000.0)
        p99=max(p99,pc.get('99.000000',0)/1000.0)
print('%12s  %5.0f  %5.0f  %7.0f  %7.0f  %s' % ('$WRATE', rb, ri, p50, p99, '$WACT'))
" 2>/dev/null || echo "$WRATE  PARSE_FAIL"
done
rm -f $DEV_FILE
