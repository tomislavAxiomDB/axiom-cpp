#!/usr/bin/env bash
# DOES READ LATENCY TRACK WRITE *IOPS* RATHER THAN WRITE BANDWIDTH?
#
# Our Gets see 166us during a light churn window (cmp-rd=0, so no compaction reads
# competing) while fio's calibration says 4KiB reads cost 65us p50 even against
# 350 MiB/s of writes. The frontier sweep therefore looked benign and misled me.
#
# THE SHAPE MISMATCH: fio's writer was 1 x 1MiB libaio qd4 -- ~350 requests/s at
# 350 MiB/s. Ours is 64 KiB O_DIRECT (async_page_writer.h, confirmed in its own
# header) -- ~4,900 requests/s at ~300 MiB/s. FOURTEEN TIMES the request rate for
# comparable bandwidth. If read latency tracks write IOPS rather than write
# bandwidth, that alone explains 65us vs 166us and the write unit becomes the lever.
#
# Both arms hold WRITE BANDWIDTH FIXED at 300 MiB/s and vary only the request size,
# against the same 8 x 4KiB sync readers. Read p50/p99 is the answer; if the two
# arms match, the write unit is exonerated and the residual is elsewhere.
#
# No code change and no DB involved -- this is a device-shape question.
set -u
DEV=${DEV_FILE:-/root/axiom-cpp/fio_frontier_test}
DUR=${DUR:-25}
OUT=bench/results/write_unit_latency.log

run() {  # $1=label  $2=extra write-job args
  local J=$(fio --output-format=json \
      --name=r --filename=$DEV --size=4G --rw=randread --bs=4k --numjobs=8 \
        --iodepth=1 --ioengine=sync --direct=1 --runtime=$DUR --time_based \
      $2 2>/dev/null)
  echo "$J" | python3 -c "
import sys,json
d=json.load(sys.stdin)
rb=sum(j['read']['bw_bytes'] for j in d['jobs'])/1048576
wb=sum(j['write']['bw_bytes'] for j in d['jobs'])/1048576
wi=sum(j['write']['iops'] for j in d['jobs'])
p50=p99=0.0
rj=[j for j in d['jobs'] if j.get('jobname')=='r']
rb=sum(j['read']['bw_bytes'] for j in rj)/1048576
ri=sum(j['read']['iops'] for j in rj)
for j in rj:
    pc=j['read'].get('clat_ns',{}).get('percentile',{})
    if pc:
        p50=max(p50,pc.get('50.000000',0)/1000.0)
        p99=max(p99,pc.get('99.000000',0)/1000.0)
print('%-22s readBW=%6.1f MiB/s readIOPS=%6.0f read_p50=%6.1fus read_p99=%7.1fus | writeBW=%6.1f MiB/s writeIOPS=%7.0f'
      % ('$1', rb, ri, p50, p99, wb, wi))
"
}

{
  echo "=== read latency vs WRITE REQUEST SIZE at fixed ~300 MiB/s write bandwidth ==="
  run "reads only"        ""
  run "1MiB writes (fio)" "--name=w --filename=$DEV --size=4G --rw=write --bs=1M   --numjobs=1  --iodepth=4 --ioengine=libaio --direct=1 --rate=300m --runtime=$DUR --time_based"
  run "64KiB x20 (OURS)"  "--name=w --filename=$DEV --size=4G --rw=write --bs=64k  --numjobs=20 --iodepth=1 --ioengine=sync   --direct=1 --rate=15m --runtime=$DUR --time_based"
  run "256KiB x5"         "--name=w --filename=$DEV --size=4G --rw=write --bs=256k --numjobs=5  --iodepth=1 --ioengine=sync   --direct=1 --rate=60m --runtime=$DUR --time_based"
  # FLUSH COMMANDS. Every calibration I have run tonight issued ZERO of them:
  # --direct=1 without fdatasync never asks the controller to commit its write
  # cache. We DO -- wal.cpp group-fsyncs on an interval, and flush/compaction fsync
  # at file close. An NVMe FLUSH stalls read service while the controller drains,
  # and that asymmetry is invisible to every ceiling and frontier number I have
  # quoted. This is the one difference between our write load and fio's that is
  # QUALITATIVE rather than a matter of degree, so it gets its own arms.
  run "64KiB x20 +fsync/8"  "--name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync --direct=1 --rate=15m --fdatasync=8  --runtime=$DUR --time_based"
  run "64KiB x20 +fsync/64" "--name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync --direct=1 --rate=15m --fdatasync=64 --runtime=$DUR --time_based"
  run "1MiB +fsync/1"       "--name=w --filename=$DEV --size=4G --rw=write --bs=1M  --numjobs=1  --iodepth=1 --ioengine=sync --direct=1 --rate=300m --fdatasync=1 --runtime=$DUR --time_based"
  echo WRITEUNITDONE
} >> "$OUT" 2>&1
