#!/usr/bin/env bash
# WHAT DOES THIS DEVICE ACTUALLY DO? Taken on a verified-idle box.
#
# WHY IT IS BEING REDONE. Every ceiling I quoted tonight is suspect:
#   - the 8x4KiB read shape measured 385-386 MiB/s (~92k IOPS) early in the session
#     and 195.5 MiB/s (~50k IOPS) later. The device's read side HALVED under
#     sustained load, so absolute comparisons across the session are meaningless.
#   - I compared a quiesced sweep from early in the session against a churn window
#     from hours later and called the 2x gap "write interference". 50k IOPS is
#     roughly what churn shows now, so part or all of that gap may be decay.
#   - the frontier constant was carried at 1.651 when the device offered 1.908, and
#     the "647 MiB/s combined ceiling" came from a RATE-LIMITED writer.
#
# So: no carried constants. Measure the shapes our code actually issues, on a cold
# box, with percentiles, and record the numbers with their conditions.
#
# SHAPES OUR CODE ISSUES (verified in source, not assumed):
#   Get           4 KiB random pread, O_DIRECT, sync, 8 threads   (database.cpp)
#   compaction rd 1 MiB sequential pread                          (sorted_run_reader.cpp)
#   flush/cmp wr  64 KiB O_DIRECT write                           (async_page_writer.h)
#   WAL           sequential append + periodic FLUSH              (wal.cpp)
# The last one matters: fio with --direct=1 and no fdatasync issues NO FLUSH
# commands, so no ceiling I have taken tonight included the cost we actually pay.
set -u
DEV=${DEV_FILE:-/root/axiom-cpp/fio_frontier_test}
D=${DUR:-20}
OUT=bench/results/device_truth.log

j() {  # $1=label  $2..=fio args for the job(s)
  local label="$1"; shift
  local J
  J=$(fio --output-format=json "$@" 2>/dev/null)
  echo "$J" | python3 -c "
import sys,json
d=json.load(sys.stdin)
def agg(sel, op):
    js=[x for x in d['jobs'] if x.get('jobname')==sel]
    if not js: return None
    bw=sum(x[op]['bw_bytes'] for x in js)/1048576
    io=sum(x[op]['iops'] for x in js)
    p50=p99=p999=0.0
    for x in js:
        pc=x[op].get('clat_ns',{}).get('percentile',{})
        if pc:
            p50=max(p50,pc.get('50.000000',0)/1000.0)
            p99=max(p99,pc.get('99.000000',0)/1000.0)
            p999=max(p999,pc.get('99.900000',0)/1000.0)
    return bw,io,p50,p99,p999
r=agg('r','read'); w=agg('w','write')
out='%-30s' % '$label'
if r: out+='  READ %7.1f MiB/s %7.0f iops  p50 %7.1f p99 %8.1f p99.9 %9.1f us' % r
if w: out+='  |  WRITE %7.1f MiB/s %7.0f iops  p99 %8.1f us' % (w[0],w[1],w[3])
print(out)
"
}

RD8="--name=r --filename=$DEV --size=4G --rw=randread --bs=4k --numjobs=8 --iodepth=1 --ioengine=sync --direct=1 --runtime=$D --time_based"
{
  echo "===== DEVICE TRUTH, cold box, $(date -u +%H:%M:%SZ) ====="
  echo "--- read side, our Get shape and beyond"
  j "4KiB rand read x8 qd1 (GET)"   $RD8
  j "4KiB rand read x1 qd32"        --name=r --filename=$DEV --size=4G --rw=randread --bs=4k --numjobs=1 --iodepth=32 --ioengine=libaio --direct=1 --runtime=$D --time_based
  j "1MiB seq read x1 qd4 (CMPCT)"  --name=r --filename=$DEV --size=4G --rw=read     --bs=1M --numjobs=1 --iodepth=4  --ioengine=libaio --direct=1 --runtime=$D --time_based
  echo "--- write side, our shapes"
  j "64KiB seq write x20 (FLUSH)"   --name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync   --direct=1 --runtime=$D --time_based
  j "1MiB seq write x1 qd4"         --name=w --filename=$DEV --size=4G --rw=write --bs=1M  --numjobs=1  --iodepth=4 --ioengine=libaio --direct=1 --runtime=$D --time_based
  echo "--- the FLUSH-command cost nothing tonight measured"
  j "64KiB write x20 +fdatasync/8"  --name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync --direct=1 --fdatasync=8 --runtime=$D --time_based
  echo "--- combined: GET reads against our write shape, and against fio's"
  j "GET + 64KiB wr x20"            $RD8 --name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync   --direct=1 --rate=15m  --runtime=$D --time_based
  j "GET + 64KiB wr x20 +fsync/8"   $RD8 --name=w --filename=$DEV --size=4G --rw=write --bs=64k --numjobs=20 --iodepth=1 --ioengine=sync   --direct=1 --rate=15m  --fdatasync=8 --runtime=$D --time_based
  j "GET + 1MiB wr qd4"             $RD8 --name=w --filename=$DEV --size=4G --rw=write --bs=1M  --numjobs=1  --iodepth=4 --ioengine=libaio --direct=1 --rate=300m --runtime=$D --time_based
  echo "DEVICETRUTHDONE"
} >> "$OUT" 2>&1
