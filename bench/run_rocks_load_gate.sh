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
binary=${ycsb_root}/build-rocks/ycsb
workload=${ROCKS_YCSB_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-96b}
log=${result_dir}/load-${record_count}.log
time_log=${result_dir}/load-${record_count}.time
status=${result_dir}/load-${record_count}.status

if [[ ! -x ${binary} ]]; then
  printf 'missing RocksDB YCSB binary: %s\n' "${binary}" >&2
  exit 2
fi
if [[ ! -f ${workload} ]]; then
  printf 'missing YCSB workload: %s\n' "${workload}" >&2
  exit 2
fi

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
  -p rocksdb.wait_for_compact_on_cleanup=true
  -s -load
)

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\nworkload=%s\n' \
    "${target}" "${record_count}" "${threads}" "${workload}"
} > "${status}"

{
  printf 'purpose=fresh RocksDB foreground and fully-compacted load gate\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\nworkload=%s\n' \
    "${target}" "${record_count}" "${threads}" "${workload}"
  printf 'completion_boundary=WaitForCompact(flush=true,close_db=true)\n'
  printf 'command='
  printf '%q ' "${command[@]}"
  printf '\n'
} > "${log}"

/usr/bin/time -v -o "${time_log}" "${command[@]}" >> "${log}" 2>&1
rc=$?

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
} > "${status}"

if [[ ${gate} != COMPLETE ]]; then
  exit 1
fi
