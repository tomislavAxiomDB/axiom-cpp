#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

result_dir=${SPLINTER_THREADQUAL_RESULT_DIR:-${repo_root}/bench/results/ycsb/splinter-100m-a-thread-qualification-20260817-v1}
status_file=${result_dir}/qualification.status
summary_file=${result_dir}/summary.tsv
base_workload=${ycsb_root}/workloads/axiom-workloada-96b
ycsb=${ycsb_root}/build-splinter/ycsb
records=${SPLINTER_THREADQUAL_RECORDS:-100000000}
operations=${SPLINTER_THREADQUAL_OPERATIONS:-100000000}
disk_gb=${SPLINTER_THREADQUAL_DISK_GB:-64}
monitor_seconds=${SPLINTER_THREADQUAL_MONITOR_SECONDS:-10}
target_prefix=${repo_root}/build/ycsb-splinter-100m-a-threadqual
run_version=${SPLINTER_THREADQUAL_RUN_VERSION:-v1}
current_timer=
current_child=
current_threads=

mkdir -p "${result_dir}"
if [[ -e ${status_file} ]]; then
  printf 'REFUSED: status already exists: %s\n' "${status_file}" >&2
  exit 2
fi
for threads in 8 16; do
  target=${target_prefix}-t${threads}-${run_version}.db
  if [[ -e ${target} ]]; then
    printf 'state=REFUSED\nexisting_path=%s\n' "${target}" > "${status_file}"
    exit 2
  fi
done
if [[ ! -x ${ycsb} || ! -f ${base_workload} ]]; then
  printf 'state=REFUSED\nreason=missing_binary_or_workload\n' > "${status_file}"
  exit 2
fi

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)
binary_sha256=$(sha256sum "${ycsb}" | awk '{print $1}')
ycsb_source_sha256=$(sha256sum \
  "${ycsb_root}/core/ycsbc.cc" \
  "${ycsb_root}/core/core_workload.cc" \
  "${ycsb_root}/splinterdb/splinterdb_db.cc" | sha256sum | awk '{print $1}')

write_status() {
  local state=$1 threads=$2 reason=${3:-none}
  {
    printf 'state=%s\nthreads=%s\nworkload=A\nupdated_utc=%s\nreason=%s\n' \
      "${state}" "${threads}" "$(date -u +%FT%TZ)" "${reason}"
    printf 'records=%s\noperations=%s\n' "${records}" "${operations}"
    printf 'repo_commit=%s\nycsb_commit=%s\nycsb_source_sha256=%s\n' \
      "${repo_commit}" "${ycsb_commit}" "${ycsb_source_sha256}"
    printf 'binary_sha256=%s\n' "${binary_sha256}"
  } > "${status_file}"
}

interrupt_run() {
  trap - INT TERM HUP
  [[ -n ${current_child} ]] && kill -TERM "${current_child}" 2>/dev/null || true
  [[ -n ${current_timer} ]] && kill -TERM "${current_timer}" 2>/dev/null || true
  [[ -n ${current_timer} ]] && wait "${current_timer}" 2>/dev/null || true
  write_status INTERRUPTED "${current_threads:-none}" signal
  exit 130
}
trap interrupt_run INT TERM HUP

monitor_pid() {
  local pid=$1 target=$2 output=$3
  while kill -0 "${pid}" 2>/dev/null; do
    local rss anon file vms dbk logical readb writeb fsavail
    local memavail cached dirty writeback
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    dbk=$(du -k "${target}" 2>/dev/null | awk '{print $1}')
    logical=$(stat -c %s "${target}" 2>/dev/null || printf 0)
    fsavail=$(df -B1 --output=avail /root | tail -n 1 | tr -d ' ')
    memavail=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo)
    cached=$(awk '/^Cached:/ {print $2}' /proc/meminfo)
    dirty=$(awk '/^Dirty:/ {print $2}' /proc/meminfo)
    writeback=$(awk '/^Writeback:/ {print $2}' /proc/meminfo)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$(date -u +%FT%TZ)" "${pid}" "${rss:-0}" "${anon:-0}" \
      "${file:-0}" "${vms:-0}" "${dbk:-0}" "${logical:-0}" \
      "${readb:-0}" "${writeb:-0}" "${fsavail:-0}" "${memavail:-0}" \
      "${cached:-0}" "${dirty:-0}" "${writeback:-0}" >> "${output}"
    sleep "${monitor_seconds}"
  done
}

run_arm() {
  local threads=$1
  local target=${target_prefix}-t${threads}-${run_version}.db
  local log=${result_dir}/splinter-A-t${threads}.log
  local resource=${result_dir}/splinter-A-t${threads}-resources.tsv
  local time_file=${result_dir}/splinter-A-t${threads}.time
  current_threads=${threads}
  write_status RUNNING "${threads}"
  printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tdb_kib\tdb_logical_bytes\tread_bytes\twrite_bytes\tfs_avail_bytes\tmem_available_kib\tcached_kib\tdirty_kib\twriteback_kib\n' > "${resource}"

  local -a command=("${ycsb}" -db splinterdb -threads "${threads}"
    -P "${base_workload}"
    -p splinterdb.dbpath="${target}"
    -p splinterdb.direct=true -p splinterdb.use_log=true
    -p splinterdb.cache_mb=1024 -p splinterdb.checkpoint_mb=1024
    -p splinterdb.disk_gb="${disk_gb}"
    -p splinterdb.page_kb=4 -p splinterdb.extent_kb=128
    -p splinterdb.memtable_mb=24 -p splinterdb.fanout=8
    -p splinterdb.io_qd=256 -p splinterdb.filter_hash_bits=26
    -p recordcount="${records}" -p operationcount="${operations}"
    -p readproportion=0.50 -p updateproportion=0.50
    -p readmodifywriteproportion=0 -p insertproportion=0
    -p scanproportion=0 -p requestdistribution=zipfian -load -run)
  {
    printf 'engine=SPLINTER workload=A threads=%s started_utc=%s\n' \
      "${threads}" "$(date -u +%FT%TZ)"
    printf 'records=%s operations=%s disk_gb=%s\n' \
      "${records}" "${operations}" "${disk_gb}"
    printf 'repo_commit=%s ycsb_commit=%s ycsb_source_sha256=%s binary_sha256=%s\n' \
      "${repo_commit}" "${ycsb_commit}" "${ycsb_source_sha256}" "${binary_sha256}"
    printf 'filesystem_before='; df -B1 --output=size,used,avail,pcent /root | tail -n 1
    printf 'command='; printf '%q ' "${command[@]}"; printf '\n'
  } > "${log}"

  /usr/bin/time -v -o "${time_file}" "${command[@]}" >> "${log}" 2>&1 &
  current_timer=$!
  current_child=
  for _ in $(seq 1 1000); do
    current_child=$(pgrep -P "${current_timer}" | head -1)
    [[ -n ${current_child} ]] && break
    kill -0 "${current_timer}" 2>/dev/null || break
    sleep 0.01
  done
  if [[ -z ${current_child} ]]; then
    wait "${current_timer}"
    local early_rc=$?
    printf 'benchmark child was not observable; timer_exit=%s\n' "${early_rc}" >> "${log}"
    write_status FAILED "${threads}" no_child
    exit 1
  fi

  monitor_pid "${current_child}" "${target}" "${resource}"
  wait "${current_timer}"
  local rc=$?
  current_timer=
  current_child=
  {
    printf 'phase_exit=%s finished_utc=%s\n' "${rc}" "$(date -u +%FT%TZ)"
    printf 'database_allocated='; du -B1 "${target}" 2>/dev/null || true
    printf 'database_logical='; stat -c %s "${target}" 2>/dev/null || true
    printf 'filesystem_after='; df -B1 --output=size,used,avail,pcent /root | tail -n 1
  } >> "${log}"

  if [[ ${rc} -ne 0 ]] ||
     ! grep -qx "Load operations(ops): ${records}" "${log}" ||
     ! grep -qx "Run operations(ops): ${operations}" "${log}" ||
     ! grep -q '^Run cleanup(sec): ' "${log}"; then
    write_status FAILED "${threads}" incomplete_or_bad_counts
    printf 'validation_failed=true payload_retained=%s\n' "${target}" >> "${log}"
    exit 1
  fi

  local load_runtime load_rate run_runtime run_rate cleanup settled peak_rss peak_anon
  load_runtime=$(awk -F': ' '/^Load runtime\(sec\):/ {print $2; exit}' "${log}")
  load_rate=$(awk -F': ' '/^Load throughput\(ops\/sec\):/ {print $2; exit}' "${log}")
  run_runtime=$(awk -F': ' '/^Run runtime\(sec\):/ {print $2; exit}' "${log}")
  run_rate=$(awk -F': ' '/^Run throughput\(ops\/sec\):/ {print $2; exit}' "${log}")
  cleanup=$(awk -F': ' '/^Run cleanup\(sec\):/ {print $2; exit}' "${log}")
  settled=$(awk -v n="${operations}" -v r="${run_runtime}" -v c="${cleanup}" \
    'BEGIN {printf "%.2f", n / (r + c)}')
  peak_rss=$(awk -F'\t' 'NR > 1 && $3 > max {max=$3} END {print max+0}' "${resource}")
  peak_anon=$(awk -F'\t' 'NR > 1 && $4 > max {max=$4} END {print max+0}' "${resource}")
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "${threads}" "${load_runtime}" "${load_rate}" "${run_runtime}" \
    "${run_rate}" "${cleanup}" "${settled}" "${peak_rss}" "${peak_anon}" \
    >> "${summary_file}"

  rm -f -- "${target}"
  printf 'payload_reclaimed=%s finished_utc=%s\n' \
    "${target}" "$(date -u +%FT%TZ)" >> "${log}"
}

printf 'threads\tload_runtime_sec\tload_ops_sec\trun_runtime_sec\trun_ops_sec\tcleanup_sec\tsettled_run_ops_sec\tpeak_rss_kib\tpeak_anon_kib\n' > "${summary_file}"
run_arm 8
run_arm 16
write_status COMPLETE all
exit 0
