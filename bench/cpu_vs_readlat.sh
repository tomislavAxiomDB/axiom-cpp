#!/bin/bash
# Does CPU SATURATION alone inflate 4KiB O_DIRECT read latency?
#
# WHY: every fio arm run tonight had idle CPUs. Our churn runs at 5.8-6.3 of 8 cores.
# The preemption check (getrusage ru_nivcsw around the pread) only rules out the CALLING
# thread being descheduled -- it says nothing about the block-layer completion path being
# delayed when the interrupt/softirq lands on a busy CPU. So this holds the IO workload
# fixed and varies ONLY CPU pressure. No writes at all, so the device sees an identical
# read stream in every arm.
#
# Reference points to beat/match:
#   idle box, 8x 4KiB qd1:            p50 65-70us  p99 208-309us  p99.9 524-1614us
#   our churn, cmp-idle windows:      pread mean 174-186us
#   our churn, q0 reads:              p99 4194us
set -u
cd /root/axiom-cpp
run() {
  local tag="$1"; local hogs="$2"
  local pids=()
  for i in $(seq 1 "$hogs"); do awk 'BEGIN{while(1){x+=1}}' & pids+=($!); done
  sleep 1
  printf "  %-14s " "$tag"
  fio --name=r --filename=/root/axiom-cpp/fio_frontier_test --size=4G --rw=randread \
      --bs=4k --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 --runtime=30 \
      --time_based --group_reporting --percentile_list=50:90:99:99.9:99.99:100 \
      --output-format=json 2>/dev/null | python3 -c "
import json,sys
d=json.load(sys.stdin)['jobs'][0]['read']; p=d['clat_ns']['percentile']
print('%6.1f MiB/s %6.0f iops | p50 %6.1f p90 %6.1f p99 %8.1f p99.9 %9.1f p99.99 %9.1f max %8.1f us' % (
 d['bw']/1024, d['iops'], p['50.000000']/1000, p['90.000000']/1000, p['99.000000']/1000,
 p['99.900000']/1000, p['99.990000']/1000, d['lat_ns']['max']/1000))
"
  for pid in "${pids[@]}"; do kill -9 "$pid" 2>/dev/null; done
  wait 2>/dev/null
}
while pgrep -x axiom-cpp > /dev/null; do sleep 3; done
echo "8x 4KiB O_DIRECT random reads, NO writes, varying CPU hogs (8 cores total):"
run "0 hogs (idle)" 0
run "4 hogs" 4
run "6 hogs" 6
run "8 hogs" 8
run "12 hogs" 12
echo CPUTESTDONE
