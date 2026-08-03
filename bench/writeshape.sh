#!/bin/bash
# WHY: fio said 286 MiB/s of writes costs foreground 4K reads only 10.8%. Our system loses
# ~28% of r/s and +57% of q0 read latency (109 -> 171us, measured with ZERO compaction reads
# in flight) at comparable write bandwidth. The candidate difference is WRITE SHAPE: our WAL
# is the only BUFFERED writer (src/wal.cpp:217 has no O_DIRECT; compaction.cpp:315 and
# flush.cpp:120 do), so it goes through page-cache writeback in bursts, while fio wrote a
# steady O_DIRECT 256KiB stream.
# GATE ON DEVICE RECOVERY FIRST -- a probe just read 29,584 iops (31% of the 95,011 baseline)
# because this ran straight after hours of load. Device-sensitive numbers are meaningless
# until it recovers; measured recovery is ~+1,200 iops/min of idle.
set -u
cd /root/axiom-cpp
S=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
F=/root/axiom-cpp/fio_frontier_test
probe() {
  fio --name=r --filename=$F --size=4G --rw=randread --bs=4k --direct=1 --ioengine=sync \
      --numjobs=8 --iodepth=1 --runtime=10 --time_based --group_reporting \
      --output-format=json 2>/dev/null | python3 -c "
import json,sys
try:
  d=json.load(sys.stdin)['jobs'][0]['read']; print('%.0f'%d['iops'])
except Exception: print('0')
"
}
echo "=== recovery gate (baseline 95,011 iops)"
for i in $(seq 1 25); do
  v=$(probe); echo "probe $i: $v iops = $(python3 -c "print('%.1f'%(100*$v/95011))")%"
  [ "$(python3 -c "print(1 if $v>=88000 else 0)")" = "1" ] && { echo "=== RECOVERED"; break; }
  sleep 150
done
arm() {
  local tag="$1"; local extra="$2"
  cat > $S/ws.fio <<EOF
[global]
direct=1
time_based
runtime=12
ramp_time=3
[fg]
filename=$F
size=4G
rw=randread
bs=4k
ioengine=sync
numjobs=8
iodepth=1
EOF
  [ -n "$extra" ] && cat "$extra" >> $S/ws.fio
  printf "  %-44s " "$tag"
  fio $S/ws.fio --output-format=json 2>/dev/null | python3 -c "
import json,sys
js=json.load(sys.stdin)['jobs']
fg=[j for j in js if j['jobname']=='fg']
tot=sum(j['read']['iops'] for j in fg); p=fg[0]['read']['clat_ns']['percentile']
w=sum(j['write']['bw'] for j in js)/1024
print('%7.0f iops  p50 %6.1f  p99 %8.1f us   writes %6.1f MiB/s'%(tot,p['50.000000']/1000,p['99.000000']/1000,w))
"
}
cat > $S/w_dio.fio <<'EOF'
[w]
filename=/root/axiom-cpp/fio_wr_test
size=6G
rw=write
bs=256k
direct=1
ioengine=io_uring
numjobs=2
iodepth=4
rate=300m
EOF
cat > $S/w_buf.fio <<'EOF'
[w]
filename=/root/axiom-cpp/fio_wr_test
size=6G
rw=write
bs=64k
direct=0
ioengine=sync
numjobs=1
rate=300m
EOF
cat > $S/w_mix.fio <<'EOF'
[w]
filename=/root/axiom-cpp/fio_wr_test
size=6G
rw=write
bs=64k
direct=0
ioengine=sync
numjobs=1
rate=200m
[w2]
filename=/root/axiom-cpp/fio_wr_test2
size=4G
rw=write
bs=256k
direct=1
ioengine=io_uring
numjobs=1
iodepth=4
rate=100m
EOF
echo "=== foreground 4K O_DIRECT reads x8 qd1 in every arm"
arm "reads only (no writes)" ""
arm "+300MB/s O_DIRECT 256K  (fio original)" $S/w_dio.fio
arm "+300MB/s BUFFERED 64K   (WAL-like)"     $S/w_buf.fio
arm "+200 buffered + 100 O_DIRECT (our mix)" $S/w_mix.fio
echo "=== WRITESHAPE DONE"
