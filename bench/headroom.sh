#!/bin/bash
# IS 92,000 iops A DEVICE LIMIT OR AN 8-THREAD LIMIT?
#
# Every "device ceiling" quoted this session came from fio at numjobs=8, iodepth=1. Eight
# synchronous threads at ~87us per read IS 92,000/s by arithmetic -- so that number may be
# describing our thread count, not the hardware. If iops keeps climbing with concurrency,
# the reference point every comparison used tonight is wrong and there is headroom nobody
# has looked at.
#
# Sweep concurrency at the matched 12.82GB footprint, then repeat with max_sectors_kb
# raised: at 128KB the kernel SPLITS our 256KB compaction reads into two requests, and
# max_hw_sectors_kb says the device would accept far larger.
set -u
cd /root/axiom-cpp
BIG=/root/axiom-cpp/fio_big_test
DEV=vda
ORIG=$(cat /sys/block/$DEV/queue/max_sectors_kb)
restore() { echo "$ORIG" > /sys/block/$DEV/queue/max_sectors_kb 2>/dev/null; }
trap restore EXIT

probe() {  # $1=label $2=numjobs $3=bs
  printf "HEADROOM %-22s jobs=%-3s bs=%-5s " "$1" "$2" "$3"
  fio --output-format=json --name=r --filename=$BIG --size=13G --rw=randread \
      --bs=$3 --direct=1 --ioengine=sync --numjobs=$2 --iodepth=1 \
      --group_reporting --time_based --runtime=30 --ramp_time=10 2>/dev/null | python3 -c "
import json,sys
raw=sys.stdin.read(); i=raw.find('{')
try: d=json.loads(raw[i:])['jobs'][0]['read']
except Exception as e: print('PARSE FAILED:',e); sys.exit(0)
p=d['clat_ns']['percentile']
print('iops=%8.0f  MiB/s=%7.1f  p50=%7.1fus  p99=%8.1fus'%(d['iops'],d['bw']/1024,p['50.000000']/1000,p['99.000000']/1000))
"
}

echo "=== A. CONCURRENCY SWEEP, 4K random reads, max_sectors_kb=$ORIG"
for n in 1 2 4 8 16 32 64; do probe "conc" "$n" 4k; done

echo "=== B. COMPACTION-SHAPED READS (256K) at max_sectors_kb=$ORIG (kernel splits into 128K)"
for n in 1 2 4 8; do probe "cmp256k-split" "$n" 256k; done

echo "=== C. same, with max_sectors_kb raised to 1024 (no split)"
echo 1024 > /sys/block/$DEV/queue/max_sectors_kb 2>/dev/null
echo "    max_sectors_kb now $(cat /sys/block/$DEV/queue/max_sectors_kb)"
for n in 1 2 4 8; do probe "cmp256k-nosplit" "$n" 256k; done
echo "=== D. 4K reads with the larger max_sectors_kb (should be unchanged -- control)"
for n in 8 32; do probe "conc-nosplit" "$n" 4k; done

restore
echo "=== restored max_sectors_kb=$(cat /sys/block/$DEV/queue/max_sectors_kb)"
echo "=== HEADROOM DONE"
