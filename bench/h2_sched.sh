#!/bin/bash
# H2: IS KYBER THROTTLING OUR READS? Kernel docs say kyber strictly limits dispatch-queue
# depth to hit latency targets (2ms read / 10ms write), and it only engages when there are
# MULTIPLE outstanding requests -- exactly our shape (8 readers + compaction + flush + WAL).
#
# BUG THIS FIXES: in the first version --output-format=json sat AFTER the second --name, so
# fio bound it to that job instead of treating it as global and emitted its normal text
# report. The JSON parser then died on the "fio-3.x" banner with "Expecting value: line 1
# column 1", which reads like a parse bug but was an fio option-placement bug. GLOBAL fio
# OPTIONS MUST PRECEDE THE FIRST --name. H1 got away with it only because it has one job.
#
# Interleaved rounds for the same reason as H1: this device swings ~2x on a 25-75s cycle,
# so three consecutive per-scheduler arms would measure phase, not scheduler.
set -u
cd /root/axiom-cpp
DEV=vda
RT=${RT:-12}
ROUNDS=${ROUNDS:-3}
FRONT=/root/axiom-cpp/fio_frontier_test
WR=/root/axiom-cpp/fio_wr_test
RAW=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad/h2_raw.txt

while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null || pgrep -x rocks_churn >/dev/null; do sleep 5; done

echo "=== H2 SCHEDULER: 4K random reads x8 + a rate-limited 300MB/s 64K write stream"
echo "===   ${ROUNDS} interleaved rounds, ${RT}s per arm; reads and writes reported together"
for r in $(seq 1 $ROUNDS); do
  for s in kyber none mq-deadline; do
    echo $s > /sys/block/$DEV/queue/scheduler 2>/dev/null
    actual=$(sed -E 's/.*\[([a-z-]+)\].*/\1/' /sys/block/$DEV/queue/scheduler)
    printf "H2 round=%d sched=%-11s " "$r" "$actual"
    fio --output-format=json \
        --name=fg --filename=$FRONT --size=4G --rw=randread --bs=4k \
        --direct=1 --ioengine=sync --numjobs=8 --iodepth=1 --runtime=$RT --time_based \
        --group_reporting \
        --name=w --filename=$WR --size=6G --rw=write --bs=64k \
        --direct=1 --ioengine=io_uring --numjobs=1 --iodepth=4 --rate=300m \
        > $RAW 2>/dev/null
    python3 - "$RAW" <<'PY'
import json,sys
try:
    js=json.load(open(sys.argv[1]))['jobs']
except Exception as e:
    # Do not let a parse failure masquerade as a measurement. Show fio's own words.
    head=open(sys.argv[1],errors='replace').read()[:300].replace('\n',' | ')
    print(f"PARSE FAILED ({e}); fio said: {head}")
    sys.exit(0)
fg=[j for j in js if j['jobname']=='fg']
w =[j for j in js if j['jobname']=='w']
ri=sum(j['read']['iops'] for j in fg)
rb=sum(j['read']['bw'] for j in fg)/1024
wb=sum(j['write']['bw'] for j in w)/1024
p=fg[0]['read']['clat_ns']['percentile']
print('read_iops=%.0f read_mibs=%.1f p50=%.1f p99=%.1f write_mibs=%.1f'
      %(ri,rb,p['50.000000']/1000,p['99.000000']/1000,wb))
PY
  done
done
echo kyber > /sys/block/$DEV/queue/scheduler 2>/dev/null
echo "=== restored scheduler: $(cat /sys/block/$DEV/queue/scheduler)"
python3 - <<'PY'
import re,statistics as st
log=open('/root/axiom-cpp/bench/results/h2_sched.log').read()
rows={}
for m in re.finditer(r'H2 round=(\d+) sched=(\S+)\s+(read_iops=.*)',log):
    rows.setdefault(m.group(2),[]).append(dict(kv.split('=') for kv in m.group(3).split()))
if rows:
    print("--- H2 MEDIANS across rounds (raw values above, in run order)")
    for s,vs in rows.items():
        out=[f"n={len(vs)}"]
        for k in ('read_iops','write_mibs','p50','p99'):
            xs=[float(v[k]) for v in vs if k in v]
            if xs: out.append(f"{k} med={st.median(xs):.0f} min={min(xs):.0f} max={max(xs):.0f}")
        print(f"  {s:12s} "+"  ".join(out))
PY
echo "=== H2 DONE"
