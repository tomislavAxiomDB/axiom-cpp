#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

if [[ $# -lt 3 || $# -gt 4 ]]; then
  printf 'usage: %s DB_DIRECTORY RECORD_COUNT RESULT_DIRECTORY [THREADS]\n' "$0" >&2
  exit 2
fi

target=$1
record_count=$2
result_dir=$3
threads=${4:-16}
nofile_limit=${ROCKS_YCSB_NOFILE_LIMIT:-262144}
block_size=${ROCKS_YCSB_BLOCK_SIZE:-8192}
block_align=${ROCKS_YCSB_BLOCK_ALIGN:-false}
max_open_files=${ROCKS_YCSB_MAX_OPEN_FILES:--1}
write_buffer_size=${ROCKS_YCSB_WRITE_BUFFER_SIZE:-}
max_write_buffers=${ROCKS_YCSB_MAX_WRITE_BUFFERS:-}
min_write_buffers_to_merge=${ROCKS_YCSB_MIN_WRITE_BUFFERS_TO_MERGE:-}
max_background_jobs=${ROCKS_YCSB_MAX_BACKGROUND_JOBS:-}
max_subcompactions=${ROCKS_YCSB_MAX_SUBCOMPACTIONS:-}
target_file_size_base=${ROCKS_YCSB_TARGET_FILE_SIZE_BASE:-}
max_bytes_for_level_base=${ROCKS_YCSB_MAX_BYTES_FOR_LEVEL_BASE:-}
l0_compaction_trigger=${ROCKS_YCSB_L0_COMPACTION_TRIGGER:-}
l0_slowdown_trigger=${ROCKS_YCSB_L0_SLOWDOWN_TRIGGER:-}
l0_stop_trigger=${ROCKS_YCSB_L0_STOP_TRIGGER:-}
pipelined_write=${ROCKS_YCSB_PIPELINED_WRITE:-}
write_thread_max_yield_usec=${ROCKS_YCSB_WRITE_THREAD_MAX_YIELD_USEC:-}
write_thread_slow_yield_usec=${ROCKS_YCSB_WRITE_THREAD_SLOW_YIELD_USEC:-}
wal_bytes_per_sync=${ROCKS_YCSB_WAL_BYTES_PER_SYNC:-}
iostat_device=${ROCKS_YCSB_IOSTAT_DEVICE:-nvme1n1}
binary=${ycsb_root}/build-rocks/ycsb
workload=${ROCKS_YCSB_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-96b}
log=${result_dir}/load-${record_count}.log
time_log=${result_dir}/load-${record_count}.time
status=${result_dir}/load-${record_count}.status
iostat_log=${result_dir}/load-${record_count}.iostat

if [[ ! -x ${binary} ]]; then
  printf 'missing RocksDB YCSB binary: %s\n' "${binary}" >&2
  exit 2
fi
if [[ ! -f ${workload} ]]; then
  printf 'missing YCSB workload: %s\n' "${workload}" >&2
  exit 2
fi

case ${nofile_limit} in
  ''|*[!0-9]*) printf 'invalid open-file limit: %s\n' "${nofile_limit}" >&2; exit 2 ;;
esac
hard_nofile_limit=$(ulimit -Hn)
if [[ ${hard_nofile_limit} != unlimited ]] && (( nofile_limit > hard_nofile_limit )); then
  printf 'requested open-file limit exceeds hard limit: requested=%s hard=%s\n' \
    "${nofile_limit}" "${hard_nofile_limit}" >&2
  exit 2
fi
current_nofile_limit=$(ulimit -Sn)
if [[ ${current_nofile_limit} != unlimited ]] && (( current_nofile_limit < nofile_limit )); then
  if ! ulimit -Sn "${nofile_limit}"; then
    printf 'unable to raise open-file limit: requested=%s current=%s hard=%s\n' \
      "${nofile_limit}" "${current_nofile_limit}" "${hard_nofile_limit}" >&2
    exit 2
  fi
fi
effective_nofile_limit=$(ulimit -Sn)

if [[ -e ${target} ]]; then
  printf 'refusing non-fresh target: %s\n' "${target}" >&2
  exit 2
fi
mkdir -p "${result_dir}"
if [[ -e ${status} ]]; then
  printf 'refusing to replace existing status: %s\n' "${status}" >&2
  exit 2
fi

command=(
  "${binary}" -db rocksdb -threads "${threads}" -P "${workload}"
  -p recordcount="${record_count}"
  -p operationcount="${record_count}"
  -p rocksdb.dbname="${target}"
  -p rocksdb.preset=meta_direct_nocache
  -p rocksdb.block_size="${block_size}"
  -p rocksdb.block_align="${block_align}"
  -p rocksdb.wait_for_compact_on_cleanup=true
)

append_property() {
  local name=$1
  local value=$2
  if [[ -n ${value} ]]; then
    command+=(-p "${name}=${value}")
  fi
}

append_property rocksdb.write_buffer_size "${write_buffer_size}"
append_property rocksdb.max_open_files "${max_open_files}"
append_property rocksdb.max_write_buffer_number "${max_write_buffers}"
append_property rocksdb.min_write_buffer_number_to_merge "${min_write_buffers_to_merge}"
append_property rocksdb.max_background_jobs "${max_background_jobs}"
append_property rocksdb.max_subcompactions "${max_subcompactions}"
append_property rocksdb.target_file_size_base "${target_file_size_base}"
append_property rocksdb.max_bytes_for_level_base "${max_bytes_for_level_base}"
append_property rocksdb.level0_file_num_compaction_trigger "${l0_compaction_trigger}"
append_property rocksdb.level0_slowdown_writes_trigger "${l0_slowdown_trigger}"
append_property rocksdb.level0_stop_writes_trigger "${l0_stop_trigger}"
append_property rocksdb.enable_pipelined_write "${pipelined_write}"
append_property rocksdb.write_thread_max_yield_usec "${write_thread_max_yield_usec}"
append_property rocksdb.write_thread_slow_yield_usec "${write_thread_slow_yield_usec}"
append_property rocksdb.wal_bytes_per_sync "${wal_bytes_per_sync}"
command+=(-s -load)

tuning_summary=$(printf \
  'block_align=%s max_open_files=%s nofile_limit=%s write_buffer_size=%s max_write_buffers=%s min_write_buffers_to_merge=%s max_background_jobs=%s max_subcompactions=%s target_file_size_base=%s max_bytes_for_level_base=%s l0=%s/%s/%s pipelined_write=%s write_thread_max_yield_usec=%s write_thread_slow_yield_usec=%s wal_bytes_per_sync=%s' \
  "${block_align}" \
  "${max_open_files}" "${effective_nofile_limit}" \
  "${write_buffer_size:-preset}" "${max_write_buffers:-preset}" \
  "${min_write_buffers_to_merge:-preset}" "${max_background_jobs:-preset}" \
  "${max_subcompactions:-preset}" "${target_file_size_base:-preset}" \
  "${max_bytes_for_level_base:-preset}" "${l0_compaction_trigger:-preset}" \
  "${l0_slowdown_trigger:-preset}" "${l0_stop_trigger:-preset}" \
  "${pipelined_write:-preset}" "${write_thread_max_yield_usec:-preset}" \
  "${write_thread_slow_yield_usec:-preset}" "${wal_bytes_per_sync:-preset}")

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\nworkload=%s\nblock_size=%s\nblock_align=%s\n' \
    "${target}" "${record_count}" "${threads}" "${workload}" "${block_size}" \
    "${block_align}"
  printf 'tuning=%s\n' "${tuning_summary}"
  printf 'iostat_device=%s\n' "${iostat_device}"
  printf 'nofile_limit=%s\n' "${effective_nofile_limit}"
} > "${status}"

{
  printf 'purpose=fresh RocksDB foreground and fully-compacted load gate\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\nworkload=%s\nblock_size=%s\nblock_align=%s\n' \
    "${target}" "${record_count}" "${threads}" "${workload}" "${block_size}" \
    "${block_align}"
  printf 'tuning=%s\n' "${tuning_summary}"
  printf 'iostat_device=%s\n' "${iostat_device}"
  printf 'nofile_limit=%s\n' "${effective_nofile_limit}"
  printf 'completion_boundary=WaitForCompact(flush=true,close_db=true)\n'
  printf 'command='
  printf '%q ' "${command[@]}"
  printf '\n'
} > "${log}"

iostat_pid=
stop_iostat() {
  if [[ -n ${iostat_pid} ]]; then
    kill "${iostat_pid}" 2>/dev/null || true
    wait "${iostat_pid}" 2>/dev/null || true
    iostat_pid=
  fi
}
trap stop_iostat EXIT INT TERM
if command -v iostat >/dev/null 2>&1; then
  iostat -dxm 1 "${iostat_device}" > "${iostat_log}" &
  iostat_pid=$!
fi

/usr/bin/time -v -o "${time_log}" "${command[@]}" >> "${log}" 2>&1
rc=$?
stop_iostat
trap - EXIT INT TERM

foreground_seconds=$(awk '/^Load runtime\(sec\):/{print $3}' "${log}" | tail -1)
cleanup_seconds=$(awk '/^Load cleanup\(sec\):/{print $3}' "${log}" | tail -1)
settled_throughput=missing
if [[ -n ${foreground_seconds} && -n ${cleanup_seconds} ]]; then
  settled_throughput=$(awk -v n="${record_count}" -v fg="${foreground_seconds}" \
    -v clean="${cleanup_seconds}" 'BEGIN { printf "%.2f", n / (fg + clean) }')
  printf 'Load settled throughput(ops/sec): %s\n' "${settled_throughput}" >> "${log}"
fi

gate=COMPLETE
gate_failures=none
add_gate_failure() {
  if [[ ${gate_failures} == none ]]; then
    gate_failures=$1
  else
    gate_failures+=",$1"
  fi
  gate=FAILED
}

if [[ ${rc} -ne 0 ]]; then
  add_gate_failure "benchmark_exit_${rc}"
fi
if ! grep -Fqx "Load operations(ops): ${record_count}" "${log}"; then
  add_gate_failure operation_count_missing_or_wrong
fi
if ! grep -Fq 'Load cleanup(sec):' "${log}"; then
  add_gate_failure cleanup_missing
fi
if ! grep -Eq '\[rocksdb\] WaitForCompact.*status=OK' "${log}"; then
  add_gate_failure wait_for_compact_missing_or_failed
fi
grep -Eq 'FATAL|Caught exception|status=(IOError|Corruption)' "${log}"
failure_scan_rc=$?
if [[ ${failure_scan_rc} -eq 0 ]]; then
  add_gate_failure fatal_or_storage_error_marker_present
elif [[ ${failure_scan_rc} -gt 1 ]]; then
  add_gate_failure log_failure_scan_error
fi

{
  printf 'state=%s\n' "${gate}"
  printf 'exit=%s\n' "${rc}"
  printf 'gate_failures=%s\n' "${gate_failures}"
  printf 'finished_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'foreground_seconds=%s\n' "${foreground_seconds:-missing}"
  printf 'cleanup_seconds=%s\n' "${cleanup_seconds:-missing}"
  printf 'settled_throughput_ops_s=%s\n' "${settled_throughput}"
  printf 'log=%s\n' "${log}"
  printf 'time_log=%s\n' "${time_log}"
  printf 'iostat_log=%s\n' "${iostat_log}"
} > "${status}"

if [[ ${gate} != COMPLETE ]]; then
  exit 1
fi
