#!/bin/bash
# TWO HYPOTHESES FOR THE cmp-idle GAP (our reads 184.9 MiB/s @ 168.8us vs fio 364 @ ~65us).
#
# H1: THE fio CEILING IS PARTLY HOST PAGE CACHE. This is virtio_blk and the guest reports
#     write_cache="write back", consistent with QEMU cache=writeback, which puts the HOST
#     page cache in the path. fio reads a 4 GB file (trivially host-cacheable); our 100M
#     dataset is ~40 GB scattered. If so, 382 MiB/s is not a device number and our 168.8us
#     is simply the truth -- which would retroactively reinterpret every fio comparison
#     made this session.
#
# H2: KYBER IS THROTTLING US. Kernel docs: kyber strictly limits dispatch-queue depth to
#     hit latency targets (2ms read / 10ms write default). It only engages with MULTIPLE
#     outstanding requests -- exactly our case (8 readers + compaction + flush).
#
# METHOD -- this is the part the first draft got wrong, twice:
#
#   (a) INTERLEAVED ROUNDS, NOT ONE-SHOT ARMS. This box's read throughput oscillates 2.03x
#       (45,544-92,547 iops) on a ~25-75s cycle with ZERO write traffic. A 15s arm is one
#       sample of a 2x-swinging process, so a 4-arm sweep measures phase, not treatment.
#       Every condition is therefore run once per round, rounds repeated, and the MEDIAN
#       across rounds reported alongside every raw value IN RUN ORDER. ABBA does not help
#       against an oscillator; interleaving plus medians does.
#
#   (b) FOOTPRINT MUST NOT BE CONFOUNDED WITH FILE IDENTITY. The old draft compared a 4G
#       range in the dedicated 4G file against 16G/64G ranges in a different, freshly
#       written file. Condition big4 below reads a 4G range INSIDE the 64G file: if big4 is
#       fast, the effect is footprint/caching; if big4 is slow while ded4 is fast, the
#       effect is the file, not the footprint.
#
#   (c) ded4 repeated every round is the no-treatment control. A control arm reading 40,059
#       when it should read ~90,000 is what exposed an entire 10-arm run as invalid earlier.
set -u
cd /root/axiom-cpp
DEV=vda
FRONT=/root/axiom-cpp/fio_frontier_test    # 4 GiB, long-lived
BIG=/root/axiom-cpp/fio_big_test           # 64 GiB
ROUNDS=${ROUNDS:-4}
RT=${RT:-12}

while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null || pgrep -x rocks_churn >/dev/null; do sleep 10; done

if [ ! -f $BIG ] || [ "$(stat -c%s $BIG 2>/dev/null || echo 0)" -lt 68719476736 ]; then
  echo "=== laying down a 64G file with real data (one-time)"
  fio --name=lay --filename=$BIG --size=64G --rw=write --bs=1M --direct=1 --ioengine=io_uring \
      --iodepth=8 --numjobs=1 --output-format=json >/dev/null 2>&1
  sync
  # 64 GiB of fresh writes leaves the device in deep background GC. Let it settle or every
  # H1 arm measures write debt instead of footprint.
  echo "=== settling 90s after the layout write"
  sleep 90
fi

# --- H1 -----------------------------------------------------------------------------
rd() {  # $1=round $2=label $3=file $4=size
  printf "H1 round=%d cond=%-6s " "$1" "$2"
  fio --name=r --filename=$3 --size=$4 --rw=randread --bs=4k --direct=1 --ioengine=sync \
      --numjobs=8 --iodepth=1 --runtime=$RT --time_based --group_reporting \
      --output-format=json 2>/dev/null | python3 -c "
import json,sys
d=json.load(sys.stdin)['jobs'][0]['read']; p=d['clat_ns']['percentile']
print('iops=%.0f mibs=%.1f p50=%.1f p99=%.1f'%(d['iops'],d['bw']/1024,p['50.000000']/1000,p['99.000000']/1000))
"
}
echo "=== H1 FOOTPRINT: 4 conditions x $ROUNDS interleaved rounds, ${RT}s each"
echo "===    ded4 = 4G range, dedicated 4G file (historical baseline + control)"
echo "===    big4 = 4G range INSIDE the 64G file (footprint vs file-identity split)"
echo "===    big16/big64 = 16G / 64G ranges inside the 64G file"
for r in $(seq 1 $ROUNDS); do
  rd $r ded4  $FRONT 4G
  rd $r big4  $BIG   4G
  rd $r big16 $BIG   16G
  rd $r big64 $BIG   64G
done

# --- H2 -----------------------------------------------------------------------------
echo "=== H2 SCHEDULER: mixed 4K reads + 300MB/s 64K writes (our actual shape), interleaved"
for r in $(seq 1 3); do
  for s in kyber none mq-deadline; do
    echo $s > /sys/block/$DEV/queue/scheduler 2>/dev/null
    printf "H2 round=%d sched=%-11s " "$r" "$s"
    fio --name=fg --filename=$FRONT --size=4G --rw=randread --bs=4k \
        --direct=1 --ioengine=sync --numjobs=8 --iodepth=1 --runtime=$RT --time_based \
        --name=w --filename=/root/axiom-cpp/fio_wr_test --size=6G --rw=write --bs=64k \
        --direct=1 --ioengine=io_uring --numjobs=1 --iodepth=4 --rate=300m \
        --output-format=json 2>/dev/null | python3 -c "
import json,sys
js=json.load(sys.stdin)['jobs']
fg=[j for j in js if j['jobname']=='fg']
tot=sum(j['read']['iops'] for j in fg); p=fg[0]['read']['clat_ns']['percentile']
w=sum(j['write']['bw'] for j in js)/1024
print('read_iops=%.0f p50=%.1f p99=%.1f write_mibs=%.1f'%(tot,p['50.000000']/1000,p['99.000000']/1000,w))
"
  done
done
echo kyber > /sys/block/$DEV/queue/scheduler 2>/dev/null
echo "=== restored scheduler: $(cat /sys/block/$DEV/queue/scheduler)"

# --- medians ------------------------------------------------------------------------
python3 - "$0" <<'PY'
import re,sys,statistics as st
log=open('/root/axiom-cpp/bench/results/ct_driver.log').read()
def summarise(tag,keyname,metrics):
    rows={}
    for m in re.finditer(tag+r' round=(\d+) '+keyname+r'=(\S+)\s+(.*)',log):
        cond=m.group(2); vals=dict(kv.split('=') for kv in m.group(3).split())
        rows.setdefault(cond,[]).append(vals)
    if not rows: return
    print(f"--- {tag} MEDIANS across rounds (raw values above, in run order)")
    for cond,vs in rows.items():
        out=[f"n={len(vs)}"]
        for k in metrics:
            xs=[float(v[k]) for v in vs if k in v]
            if xs: out.append(f"{k} med={st.median(xs):.0f} min={min(xs):.0f} max={max(xs):.0f}")
        print(f"  {cond:12s} "+"  ".join(out))
summarise('H1','cond',['iops','p50'])
summarise('H2','sched',['read_iops','write_mibs','p50'])
PY
echo "=== CEILING TRUTH DONE"
