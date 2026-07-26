#!/bin/bash
# P1 (revised): characterize the STORAGE CAP of this volume, and detect burst credits.
#
# This box is a KVM guest on UpCloud with virtio-blk (/dev/vda2, ext4, write_cache=write
# back, scheduler=none, nr_requests=256, max_sectors_kb=1280). We do not control the
# physical media, cannot purge it, and cannot reach it directly -- so SNIA-style SSD
# preconditioning is the wrong instrument. What actually bounds throughput is a
# provider-imposed cap, and the question that matters for measurement validity is
# whether that cap is STABLE over the length of a benchmark run.
#
# If the plan has burst credits, a sustained constant load shows a STEP DOWN partway
# through as credits deplete. That would explain the monotonic run-to-run degradation
# previously attributed to "box drift" (6.9% across this session, ~20% over 5 runs
# historically) far better than either a flaky machine or SSD garbage collection --
# and unlike those, it cannot be cancelled by counterbalancing, only avoided by
# measuring after depletion.
#
# Emits one line per 10s window so the shape over time is visible, not just the mean.
set -u
OUT=${1:-/root/axiom-cpp/bench/results}
DIR=${BENCH_DIR:-/root/axiom-cpp/build/fiotest}
DUR=${DUR:-600}            # 10 min: long enough for a credit step to appear
SIZE=${SIZE:-8G}
mkdir -p "$DIR" "$OUT"

run() {  # name rw bs numjobs
  local name=$1 rw=$2 bs=$3 nj=$4
  echo "### $name rw=$rw bs=$bs jobs=$nj dur=${DUR}s"
  fio --name="$name" --directory="$DIR" --rw="$rw" --bs="$bs" --numjobs="$nj" \
      --size="$SIZE" --direct=1 --ioengine=libaio --iodepth=8 --group_reporting \
      --time_based --runtime="$DUR" --ramp_time=5 \
      --log_avg_msec=10000 --write_bw_log="$OUT/${name}" \
      --output-format=json --output="$OUT/${name}.json" 2>&1 | tail -2
  # per-window bandwidth (KB/s in col 2) -> MB/s, so a credit step is visible
  if [ -f "$OUT/${name}_bw.1.log" ]; then
    echo "  per-10s-window MB/s:"
    awk -F, '{printf "%.0f ", $2/1000} END{print ""}' "$OUT/${name}_bw.1.log" | fold -w 110 | sed 's/^/    /'
  fi
}

echo "=== SUSTAINED CAP PROBE ($(date -u +%FT%TZ)) ==="
echo "device: $(findmnt -no SOURCE --target "$DIR")  fs: $(findmnt -no FSTYPE --target "$DIR")"
run capw_1m_j1  write     1m  1
run capr_1m_j1  read      1m  1
echo "done. A flat series = hard cap. A step down = burst credits depleting."
