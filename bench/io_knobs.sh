#!/usr/bin/env bash
# READ LATENCY UNDER BACKGROUND WRITES: sysfs knob matrix, fio-measured.
# Shape mirrors a merge window: 1MB sequential writes (qd8, O_DIRECT) plus 8
# synchronous 4k random readers -- exactly what the DB does to itself.
# Judge each config on READ p50/p99/mean vs WRITE bandwidth retained.
set -u
Q=/sys/block/vda/queue
D=/root/axiom-cpp/bench/results/io_knobs
mkdir -p "$D"
set_knobs() { # sched read_lat max_sectors nr_req rot wbt
  echo "$1" > $Q/scheduler 2>/dev/null
  [ "$1" = kyber ] && echo "$2" > $Q/iosched/read_lat_nsec 2>/dev/null
  echo "$3" > $Q/max_sectors_kb 2>/dev/null
  echo "$4" > $Q/nr_requests 2>/dev/null
  echo "$5" > $Q/rotational 2>/dev/null
  echo "$6" > $Q/wbt_lat_usec 2>/dev/null
}
run() { # name
  fio --name=w --filename=/root/fio_w.bin --size=6G --rw=write --bs=1M --iodepth=8 \
      --ioengine=libaio --direct=1 --time_based --runtime=25 \
      --name=r --filename=/root/fio_r.bin --size=6G --rw=randread --bs=4k --numjobs=8 \
      --iodepth=1 --ioengine=psync --direct=1 --time_based --runtime=25 \
      --group_reporting --output="$D/$1.json" --output-format=json >/dev/null 2>&1
  python3 - "$D/$1.json" "$1" <<'PY'
import json,sys
j=json.load(open(sys.argv[1])); jobs=j["jobs"]
w=max(jobs,key=lambda x:x["write"]["bw_bytes"]); r=max(jobs,key=lambda x:x["read"]["iops"])
lat=r["read"]["clat_ns"]; p=lat.get("percentile",{})
print(f'{sys.argv[2]:22s} reads {r["read"]["iops"]:7.0f} IOPS  p50 {p.get("50.000000",0)/1e3:6.0f}us  '
      f'p99 {p.get("99.000000",0)/1e3:7.0f}us  mean {lat["mean"]/1e3:6.0f}us | write {w["write"]["bw_bytes"]/1e6:5.0f} MB/s')
PY
}
echo "=== read-latency knob matrix (25s each) ==="
# ROUND 2: one variable at a time from the round-1 winner
# (max_sectors=128, nr_requests=256, rot=0, kyber read_lat=200us).
# Round 1's last three rows were CONFOUNDED by an inherited nr_requests=32.
set_knobs kyber 200000  128 256 0 75000; run r2_base_ms128
set_knobs kyber 100000  128 256 0 75000; run r2_readlat100us
set_knobs kyber 500000  128 256 0 75000; run r2_readlat500us
set_knobs kyber 200000   64 256 0 75000; run r2_maxsect64
set_knobs kyber 200000  256 256 0 75000; run r2_maxsect256
set_knobs mq-deadline 0  128 256 0  2000; run r2_mqdl_wbt2ms
set_knobs none 0         128 256 0 75000; run r2_none_ms128
set_knobs kyber 200000 1280 256 1 75000   # restore baseline
rm -f /root/fio_w.bin /root/fio_r.bin
echo "=== matrix done (knobs restored to baseline) ==="
