#!/usr/bin/env bash
# Isolate metadata-style buffered writes + fsync under a scan-like read queue.
# Reads ONLY an already-closed Axiom database. Writes new 64-MiB metadata-style
# scratch files, plus an optional, explicitly bounded PROBE_BURST_MB per case.
# Each case owns its fio processes as one deliberate mixed workload.
# Pre/post fiocal brackets also rewrite the existing calibration file; the
# sizes above are new probe payloads, not total physical device writes.
# Usage: bash bench/probe_metadata_under_reads.sh CLOSED_DB RESULT_DIR
# Run in a tracked systemd service; never alongside a database benchmark.
set -euo pipefail
export TZ=UTC
db=${1:?closed database directory}; out=${2:?new result directory}
repo_root=${PROBE_REPO_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
burst_mb=${PROBE_BURST_MB:-0}
file_limit=${PROBE_READ_FILE_LIMIT:-0} # 0 = every SST, not an 8-GiB subset.
dry_run=${PROBE_DRY_RUN:-0}
modes=${PROBE_MODES:-"buffered direct"}
for value in "$burst_mb" "$file_limit"; do
  [[ $value =~ ^(0|[1-9][0-9]*)$ && ${#value} -le 8 ]] || exit 2
done
(( burst_mb <= 2048 )) || { echo 'burst limit is 2048 MiB per case' >&2; exit 2; }
for mode in $modes; do
  [[ $mode == buffered || $mode == direct ]] || exit 2
done
[[ -n $modes ]] || exit 2
if [[ $dry_run != 1 ]] && { pgrep -x ycsb >/dev/null || pgrep -x fio >/dev/null; }; then
  echo 'refusing to overlap an active benchmark' >&2; exit 3
fi
[[ -d $db && ! -e $out ]] || { echo 'need a closed DB and NEW output directory' >&2; exit 2; }
mapfile -t candidates < <(rg --files "$db" -g '*.sst' | sort)
(( ${#candidates[@]} > 0 )) || exit 2
count=${#candidates[@]}
if (( file_limit > 0 && count > file_limit )); then count=$file_limit; fi
files=(); names=()
for ((i=0; i<count; ++i)); do
  files+=("${candidates[i * ${#candidates[@]} / count]}")
  names+=("$(basename "${files[-1]}")")
done
# fio limits each option value to 4096 characters. Partition the full SST set
# across jobs instead of silently shrinking the read working set to 128 files.
# Every SST belongs to exactly one job (small fixtures use fewer jobs).
jobs=96; (( count >= jobs )) || jobs=$count
read_command=(fio --readonly --directory="$db"
    --allow_file_create=0 --rw=randread --bs=4k --direct=1 --ioengine=io_uring
    --iodepth=4 --numjobs=1 --file_service_type=random --time_based --runtime=60
    --group_reporting --log_avg_msec=1000 --log_unix_epoch=1)
read_jobs=()
for ((job=0; job<jobs; ++job)); do
  filename=''
  for ((i=job; i<count; i+=jobs)); do
    [[ ${names[i]} != *:* && ${names[i]} != */* ]] || exit 2
    filename+="${names[i]}:"
  done
  filename=${filename%:}
  (( ${#filename} < 4096 )) || { echo 'too many SST names in one fio job' >&2; exit 2; }
  read_jobs+=(--name="reads-$job" --filename="$filename")
  if [[ $dry_run == 1 ]]; then printf 'read_job %s %s\n' "$job" "$filename"; fi
done
if [[ $dry_run == 1 ]]; then
  printf 'burst_bytes_per_case %s\nmetadata_bytes_per_case 67108864\n' "$((burst_mb * 1048576))"
  exit 0
fi
mkdir "$out"
printf 'state=RUNNING\nunit=%s\nservice_pid=%s\nstarted_utc=%s\nresult_dir=%s\n' \
  "${PROBE_UNIT:-foreground}" "$$" "$(date -u +%FT%TZ)" "$out" > "$out/tracked-service.status"
reader_pid=''
cleanup() {
  local rc=$?
  if [[ -n $reader_pid ]]; then kill "$reader_pid" 2>/dev/null || true; wait "$reader_pid" 2>/dev/null || true; fi
  printf 'state=EXITED\nexit=%s\nfinished_utc=%s\n' "$rc" "$(date -u +%FT%TZ)" >> "$out/tracked-service.status"
}
trap cleanup EXIT
printf '%s\n' "${files[@]}" > "$out/read-files.txt"
"${read_command[@]}" --parse-only "${read_jobs[@]}" > "$out/read-parse.log" 2>&1
printf 'read_files=%s threads=%s depth_per_thread=4 read_bs=4096 write_bytes=67108864 write_bs=65536 burst_mb=%s\n' "$count" "$jobs" "$burst_mb" >> "$out/tracked-service.status"
for mode in $modes; do
  env DEV_FILE=/mnt/nvme1/fio_frontier_test DUR=10 DURC=10 \
    bash "$repo_root/bench/fiocal.sh" "metadata-$mode-pre" > "$out/$mode-cal-pre.log" 2>&1
  # Global readonly prevents fio from modifying any of the database files.
  "${read_command[@]}" \
    --write_lat_log="$out/$mode-read" --output-format=json "${read_jobs[@]}" \
    > "$out/$mode-read.json" 2> "$out/$mode-read.stderr" &
  reader_pid=$!
  sleep 10
  kill -0 "$reader_pid" 2>/dev/null || { wait "$reader_pid"; echo 'reader exited before writer start' >&2; exit 1; }
  if (( burst_mb > 0 )); then
    printf 'mode=%s burst_start_utc=%s\n' "$mode" "$(date -u +%FT%TZ)" >> "$out/tracked-service.status"
    fio --name=burst --filename="$out/$mode-burst.bin" --rw=write --bs=64k \
      --size="${burst_mb}M" --fallocate=none --direct=1 --ioengine=io_uring \
      --iodepth=64 --numjobs=1 --end_fsync=1 --output-format=json \
      > "$out/$mode-burst.json" 2> "$out/$mode-burst.stderr"
    jq -e --argjson bytes "$((burst_mb * 1048576))" \
      'all(.jobs[]; .error == 0) and ([.jobs[].write.io_bytes] | add == $bytes)' "$out/$mode-burst.json" >/dev/null
    printf 'mode=%s burst_end_utc=%s\n' "$mode" "$(date -u +%FT%TZ)" >> "$out/tracked-service.status"
  fi
  kill -0 "$reader_pid" 2>/dev/null || { wait "$reader_pid"; echo 'reader exited before metadata write' >&2; exit 1; }
  direct=0; [[ $mode != direct ]] || direct=1
  printf 'mode=%s write_start_utc=%s\n' "$mode" "$(date -u +%FT%TZ)" >> "$out/tracked-service.status"
  # Exactly 1024 * 64 KiB, followed by an explicit measured fsync. No
  # preallocation (the same grow-write-fsync shape as atomic metadata files).
  /usr/bin/time -v -o "$out/$mode-write.time" fio --name=metadata \
    --filename="$out/$mode.bin" --rw=write --bs=64k --size=64M \
    --fallocate=none --direct="$direct" --ioengine=sync --iodepth=1 \
    --numjobs=1 --fsync=512 --end_fsync=1 --output-format=json \
    > "$out/$mode-write.json" 2> "$out/$mode-write.stderr"
  jq -e 'all(.jobs[]; .error == 0) and ([.jobs[].write.io_bytes] | add == 67108864)' "$out/$mode-write.json" >/dev/null
  jq -e '[.jobs[].sync.total_ios] | add >= 1' "$out/$mode-write.json" >/dev/null
  kill -0 "$reader_pid" 2>/dev/null || { wait "$reader_pid"; echo 'reader ended before metadata writer completed' >&2; exit 1; }
  printf 'mode=%s write_end_utc=%s\n' "$mode" "$(date -u +%FT%TZ)" >> "$out/tracked-service.status"
  wait "$reader_pid"; reader_pid=''
  jq -e 'all(.jobs[]; .error == 0)' "$out/$mode-read.json" >/dev/null
  jq -e '[.jobs[].read.iops] | add > 200000' "$out/$mode-read.json" >/dev/null
  env DEV_FILE=/mnt/nvme1/fio_frontier_test DUR=10 DURC=10 \
    bash "$repo_root/bench/fiocal.sh" "metadata-$mode-post" > "$out/$mode-cal-post.log" 2>&1
done
