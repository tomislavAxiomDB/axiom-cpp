#!/bin/bash
# IS MY BUFFERED fio ARM A STRAWMAN FOR OUR WAL?
# The arm that showed buffered writeback costing 12.8x more reads per byte than O_DIRECT
# used `direct=0` with NO fsync: dirty pages accumulate unboundedly and the kernel flusher
# dumps them in large uncoordinated bursts. Our WAL is NOT in that regime -- it fsyncs every
# 5ms (database.cpp:4046) and measured dirty pages are 0.9MB mean / 4.7MB max.
# If buffered+periodic-fsync behaves like O_DIRECT, then our WAL was ALREADY effectively
# direct, which explains why converting it gained nothing at matched write rate (dio_4m:
# writes identical, reads -3.6%).
# At 300 MiB/s, 5ms = ~1.5MB between syncs = ~24 writes of 64k -> fdatasync=24.
# GATE on device recovery, then run the arms FORWARD and REVERSED so drift cancels.
set -u
cd /root/axiom-cpp
S=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
F=/root/axiom-cpp/fio_frontier_test
probe() {
  fio --name=r --filename=$F --size=4G --rw=randread --bs=4k --direct=1 --ioengine=sync \
      --numjobs=8 --iodepth=1 --runtime=10 --time_based --group_reporting \
      --output-format=json 2>/dev/null | python3 -c "
import json,sys
try: print('%.0f'%json.load(sys.stdin)['jobs'][0]['read']['iops'])
except Exception: print('0')
"
}
echo "=== recovery gate (baseline 95,011)"
for i in $(seq 1 25); do
  v=$(probe); echo "probe $i: $v iops"
  [ "$(python3 -c "print(1 if $v>=88000 else 0)")" = "1" ] && { echo "=== RECOVERED"; break; }
  sleep 150
done
arm() {
  local tag="$1"; local wopts="$2"
  cat > $S/wm.fio <<EOF
[global]
time_based
runtime=12
ramp_time=3
[fg]
filename=$F
size=4G
rw=randread
bs=4k
direct=1
ioengine=sync
numjobs=8
iodepth=1
EOF
  if [ -n "$wopts" ]; then
    cat >> $S/wm.fio <<EOF
[w]
filename=/root/axiom-cpp/fio_wr_test
size=6G
rw=write
bs=64k
ioengine=sync
numjobs=1
rate=300m
$(echo "$wopts" | tr ';' '\n')
EOF
  fi
  printf "RESULT %-30s " "$tag"
  fio $S/wm.fio --output-format=json 2>/dev/null | python3 -c "
import json,sys
js=json.load(sys.stdin)['jobs']
fg=[j for j in js if j['jobname']=='fg']
tot=sum(j['read']['iops'] for j in fg); p=fg[0]['read']['clat_ns']['percentile']
w=sum(j['write']['bw'] for j in js)/1024
print('%7.0f iops  p50 %6.1f  p99 %8.1f  writes %6.1f MiB/s'%(tot,p['50.000000']/1000,p['99.000000']/1000,w))
"
}
echo "=== PASS 1 (forward)"
arm "noWrites"        ""
arm "buf_nofsync"     "direct=0"
arm "buf_fsync24"     "direct=0;fdatasync=24"
arm "buf_fsync8"      "direct=0;fdatasync=8"
arm "odirect"         "direct=1"
echo "=== PASS 2 (reversed)"
arm "odirect"         "direct=1"
arm "buf_fsync8"      "direct=0;fdatasync=8"
arm "buf_fsync24"     "direct=0;fdatasync=24"
arm "buf_nofsync"     "direct=0"
arm "noWrites"        ""
echo "=== FSYNC MODEL DONE"
python3 - <<'PY'
import re,collections
v=collections.defaultdict(list)
for l in open("bench/results/wm_driver.log",errors="ignore"):
    m=re.match(r'RESULT (\S+)\s+(\d+) iops',l)
    if m: v[m.group(1)].append(int(m.group(2)))
print(f"\n{'arm':16s} {'pass1':>8s} {'pass2':>8s} {'mean':>8s}  vs noWrites")
base=sum(v.get('noWrites',[0]))/max(1,len(v.get('noWrites',[])))
for k in ("noWrites","buf_nofsync","buf_fsync24","buf_fsync8","odirect"):
    a=v.get(k,[])
    if not a: continue
    m=sum(a)/len(a)
    print(f"{k:16s} {a[0]:8d} {(a[1] if len(a)>1 else 0):8d} {m:8.0f}  {100*(m-base)/base:+7.2f}%")
PY
