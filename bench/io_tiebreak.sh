#!/usr/bin/env bash
# Round-2 top three are within run-to-run variance (~5-9%). Repeat each 3x and
# compare MEANS before choosing a default.
set -u
Q=/sys/block/vda/queue
D=/root/axiom-cpp/bench/results/io_knobs
mkdir -p "$D"
apply() { echo "$1" > $Q/scheduler; [ "$1" = kyber ] && echo "$2" > $Q/iosched/read_lat_nsec
          echo 128 > $Q/max_sectors_kb; echo 256 > $Q/nr_requests; echo 0 > $Q/rotational
          echo "$3" > $Q/wbt_lat_usec 2>/dev/null; }
one() {
  fio --name=w --filename=/root/fio_w.bin --size=6G --rw=write --bs=1M --iodepth=8 \
      --ioengine=libaio --direct=1 --time_based --runtime=20 \
      --name=r --filename=/root/fio_r.bin --size=6G --rw=randread --bs=4k --numjobs=8 \
      --iodepth=1 --ioengine=psync --direct=1 --time_based --runtime=20 \
      --group_reporting --output="$D/tb.json" --output-format=json >/dev/null 2>&1
  python3 - "$D/tb.json" <<'PY'
import json,sys
j=json.load(open(sys.argv[1])); jobs=j["jobs"]
w=max(jobs,key=lambda x:x["write"]["bw_bytes"]); r=max(jobs,key=lambda x:x["read"]["iops"])
lat=r["read"]["clat_ns"]; p=lat.get("percentile",{})
print(f'{r["read"]["iops"]:.0f} {lat["mean"]/1e3:.0f} {p.get("99.000000",0)/1e3:.0f} {w["write"]["bw_bytes"]/1e6:.0f}')
PY
}
for cfg in "kyber 200000 75000" "kyber 500000 75000" "mq-deadline 0 2000"; do
  set -- $cfg; apply "$1" "$2" "$3"
  I=0; M=0; P=0; W=0
  for rep in 1 2 3; do
    read a b c d <<<"$(one)"; I=$((I+a)); M=$((M+b)); P=$((P+c)); W=$((W+d))
  done
  printf "%-22s iops %6d  mean %4dus  p99 %5dus  write %3d MB/s  (3-rep means)\n" \
    "$1/$2" $((I/3)) $((M/3)) $((P/3)) $((W/3))
done
echo kyber > $Q/scheduler; echo 200000 > $Q/iosched/read_lat_nsec
rm -f /root/fio_w.bin /root/fio_r.bin
