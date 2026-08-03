#!/bin/bash
# CAN WE KEEP O_DIRECT'S READ WIN WITHOUT THE PUT COST?
# Measured first pair: O_DIRECT WAL gives reads +37.8% but w/s -35.3%, churn wall +55%,
# put p99 57->213us, p99.9 213->786us.
# MECHANISM: the drainer flushes every 64KB (include/wal.h:18). At 264 MiB/s that is
# ~4,200 flushes/s, and under O_DIRECT each BLOCKS ~200us -> ~0.84 s of blocking per second
# on ONE drainer thread. It saturates, the 8MB ring backs up, Puts stall.
# FIX UNDER TEST: raise the flush unit so there are far fewer blocking round-trips.
#   1MB -> ~264 flushes/s; even at 1ms each that is 0.26 s/s. 16x fewer blocking calls.
# Larger units should ALSO be gentler on reads (fio: O_DIRECT 256K costs 12.2 reads/s per
# MiB/s), so this may extend the read win rather than trade against it.
# Durability unchanged in substance: the loss window is bounded by the 5ms group fsync,
# and at 264 MiB/s a 1MB buffer fills every ~3.8ms -- more often than the fsync fires.
# Arms (all O_DIRECT), each vs the buffered baseline already measured:
#   64KB (current), 256KB, 1MB, 4MB
set -u
cd /root/axiom-cpp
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
while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 5; done
echo "=== recovery gate"
for i in $(seq 1 25); do
  v=$(probe); echo "probe $i: $v iops"
  [ "$(python3 -c "print(1 if $v>=88000 else 0)")" = "1" ] && { echo "=== RECOVERED"; break; }
  sleep 150
done
run() {
    local tag="$1"; local d="$2"; local mb="$3"
    while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; do sleep 3; done
    rm -rf build-noinst/churn-data
    echo "=== ARM $tag direct=$d wal_bytes=$mb $(date +%H:%M:%S)"
    AXIOM_WAL_DIRECT=$d AXIOM_WAL_MAX_BYTES=$mb AXIOM_WAL_MAX_ENTRIES=1000000 \
      AXIOM_MT_NEGFILTER=1 AXIOM_CMPRD_MAX=2 AXIOM_CMP_READ_PAGES=64 AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 20000000 --churn-ops 60000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/du_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
run buf_64k   0 65536
run dio_64k   1 65536
run dio_256k  1 262144
run dio_1m    1 1048576
run dio_4m    1 4194304
run buf_64k2  0 65536
echo "=== WAL UNIT SWEEP DONE"
python3 - <<'PY'
import re
def one(t):
    try: L=open(f"bench/results/du_{t}.log",errors="ignore").read().splitlines()
    except OSError: return None
    rs=[];ws=[];cd=None;put={}
    for l in L:
        if 'churn done' in l:
            m=re.search(r'\[([\d.]+) s\]',l)
            if m: cd=float(m.group(1))
        if 'CHURN put-latency' in l:
            for k in ('p50','p99','p99.9','max'):
                m=re.search(rf'(?<![\d.]){re.escape(k)}=([\d.]+)us',l)
                if m: put[k]=float(m.group(1))
        mw=re.search(r'w/s=(\d+)',l); mr=re.search(r'r/s=(\d+)',l)
        if mw and mr: ws.append(int(mw.group(1))); rs.append(int(mr.group(1)))
    if not rs: return None
    return dict(t=t,mr=sum(rs)/len(rs),mw=sum(ws)/len(ws),cd=cd,put=put)
print(f"{'arm':10s} {'meanR':>8s} {'meanW':>9s} {'churn_s':>8s} {'put_p50':>8s} {'put_p99':>9s} {'put_p999':>9s}")
base=None
for t in ("buf_64k","dio_64k","dio_256k","dio_1m","dio_4m","buf_64k2"):
    r=one(t)
    if not r: print(f"{t:10s} (missing)"); continue
    p=r['put']
    print(f"{t:10s} {r['mr']:8.0f} {r['mw']:9.0f} {str(r['cd']):>8s} {p.get('p50',0):8.3f} {p.get('p99',0):9.2f} {p.get('p99.9',0):9.2f}")
    if t=="buf_64k": base=r
if base:
    print(f"\nvs buffered/64KB baseline (meanR {base['mr']:.0f}, meanW {base['mw']:.0f}, put p99 {base['put'].get('p99',0):.1f}us):")
    for t in ("dio_64k","dio_256k","dio_1m","dio_4m"):
        r=one(t)
        if not r: continue
        print(f"  {t:9s} reads {100*(r['mr']-base['mr'])/base['mr']:+7.2f}%   writes {100*(r['mw']-base['mw'])/base['mw']:+7.2f}%   "
              f"put p99 {100*(r['put'].get('p99',0)-base['put'].get('p99',1))/base['put'].get('p99',1):+8.2f}%")
PY
