#!/usr/bin/env bash
# Hypothesis (2026-09-07): reads of RECENTLY WRITTEN data slow down ~30 s after a
# large write burst ends and stay slow for 1-3 min while the SSD migrates the
# fresh data internally; reads of old data are unaffected (the fio canary read
# at 0.215 ms while the process's reads of a just-written run took 0.96 ms).
# Earlier probes read the fresh file IMMEDIATELY after writing (fast) and the
# old file afterwards (fast), which is consistent with this and tests nothing.
#
#   1  write BURST_GB to a new file (as a fold does: 24 writers, 64 KiB direct)
#   2  wait IDLE_S seconds doing nothing
#   3  for 180 s: 96 random 4 KiB readers on the FRESH file  +  1 canary reader
#      (QD1) on an OLD file, both with 1 s latency logs
# This is NOT a matched fresh-vs-old test: the populations differ in queue
# depth and working-set size. Preserve raw measurements; do not infer firmware
# behavior from that contrast. DRY_RUN=1 validates geometry without disk I/O.
set -euo pipefail
burst_gb=${BURST_GB:-64}; idle_s=${IDLE_S:-40}; writers=${WRITERS:-24}
for value in "$burst_gb" "$idle_s" "$writers"; do
  [[ $value =~ ^[0-9]+$ ]] || { echo 'integer arguments required' >&2; exit 2; }
done
(( burst_gb >= 1 && burst_gb <= 1024 && writers >= 1 && writers <= 256 )) || exit 2
total_bytes=$((burst_gb * 1024 * 1024 * 1024))
total_blocks=$((total_bytes / 65536))
dir=${1:-}
if [[ ${DRY_RUN:-0} == 1 ]]; then
  dir=${dir:-/not-created/axiom-fresh-probe}
else
  if pgrep -x ycsb >/dev/null || pgrep -x fio >/dev/null; then
    echo 'refusing to overlap an active benchmark' >&2; exit 3
  fi
  if [[ -z $dir ]]; then dir=$(mktemp -d /mnt/nvme1/axiom-fresh-probe.XXXXXX); fi
  mkdir -p "$dir"
fi
old=$dir/old.bin; new=$dir/new.bin
# Explicit disjoint extents; fio size is PER JOB. Split whole 64-KiB blocks,
# distributing the remainder, so even a total not divisible by WRITERS is exact.
burst=(fio --rw=write --bs=64k --direct=1 --ioengine=libaio --iodepth=8
       --numjobs=1 --group_reporting --output-format=json)
offset=0
for ((job=0; job<writers; ++job)); do
  blocks=$((total_blocks / writers + (job < total_blocks % writers)))
  bytes=$((blocks * 65536))
  burst+=(--name="burst-$job" --filename="$new" --offset="$offset" --size="$bytes")
  if [[ ${DRY_RUN:-0} == 1 ]]; then printf '%s\t%s\t%s\n' "$job" "$offset" "$bytes"; fi
  offset=$((offset + bytes))
done
[[ $offset == "$total_bytes" ]] || exit 2
if [[ ${DRY_RUN:-0} == 1 ]]; then exit 0; fi
[[ ! -e $new ]] || { echo "refusing to overwrite $new" >&2; exit 2; }
printf 'total_bytes=%s writers=%s utc=%s\n' "$total_bytes" "$writers" "$(date -u +%FT%TZ)" > "$dir/probe.env"
[[ -f $old ]] || fio --name=mkold --filename="$old" --size=8G --rw=write --bs=1M --direct=1 --ioengine=libaio --iodepth=16 --output-format=json > "$dir/prepare-old.json"
echo "== write ${burst_gb} GiB TOTAL across $writers disjoint writers"
"${burst[@]}" > "$dir/burst.json"
jq -e --argjson expected "$total_bytes" '[.jobs[].write.io_bytes] | add == $expected' "$dir/burst.json" >/dev/null
jq -e 'all(.jobs[]; .error == 0)' "$dir/burst.json" >/dev/null
[[ $(stat -c %s "$new") == "$total_bytes" ]] || { echo 'unexpected file size' >&2; exit 1; }
echo "== idle ${idle_s} s"; sleep "$idle_s"
fio --readonly --name=fresh --filename="$new" --rw=randread --bs=4k --direct=1 --ioengine=io_uring --iodepth=4 --numjobs=96 --time_based --runtime=180 --group_reporting --log_avg_msec=1000 --log_unix_epoch=1 --write_lat_log="$dir/fresh" --output-format=json \
    --name=canary --new_group --filename="$old" --rw=randread --bs=4k --direct=1 --ioengine=io_uring --iodepth=1 --numjobs=1 --time_based --runtime=180 --log_avg_msec=1000 --log_unix_epoch=1 --write_lat_log="$dir/canary" \
    > "$dir/reads.json"
echo "Raw per-job logs and JSON retained in $dir (absolute epoch milliseconds)."
