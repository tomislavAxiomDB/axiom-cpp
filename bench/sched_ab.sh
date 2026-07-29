#!/usr/bin/env bash
# IO scheduler A/B under the merge-window shape: 1MB seq write stream (qd8)
# + 8 sync 4k random readers, 30s per scheduler. Judge: read p50/p99 lat
# vs write bandwidth retained.
set -u
D=/root/axiom-cpp/bench/results/fio_sched
mkdir -p "$D"
run_one() {
  local name="$1"
  fio --name=mergewrite --filename=/root/fio_ab_w.bin --size=8G --rw=write \
      --bs=1M --iodepth=8 --ioengine=libaio --direct=1 --time_based --runtime=30 \
      --name=reads --filename=/root/fio_ab_r.bin --size=8G --rw=randread \
      --bs=4k --numjobs=8 --iodepth=1 --ioengine=psync --direct=1 --time_based --runtime=30 \
      --group_reporting --output="$D/$name.json" --output-format=json > /dev/null 2>&1
  python3 - "$D/$name.json" "$name" <<'PY'
import json,sys
j=json.load(open(sys.argv[1]))
w=[x for x in j["jobs"] if x["jobname"]=="mergewrite"][0]
r=[x for x in j["jobs"] if x["jobname"]=="reads"][0]
lat=r["read"]["clat_ns"]
pct=lat.get("percentile",{})
print(f'{sys.argv[2]}: write {w["write"]["bw_bytes"]/1e6:.0f} MB/s | reads {r["read"]["iops"]:.0f} IOPS, p50 {pct.get("50.000000",0)/1e3:.0f}us, p99 {pct.get("99.000000",0)/1e3:.0f}us, mean {lat["mean"]/1e3:.0f}us')
PY
}
echo none > /sys/block/vda/queue/scheduler
run_one none
echo mq-deadline > /sys/block/vda/queue/scheduler
run_one mqdl
echo kyber > /sys/block/vda/queue/scheduler
run_one kyber_default
echo 200000 > /sys/block/vda/queue/iosched/read_lat_nsec
run_one kyber_200us
echo none > /sys/block/vda/queue/scheduler
rm -f /root/fio_ab_w.bin /root/fio_ab_r.bin
echo "SCHED AB DONE (scheduler restored to none)"
