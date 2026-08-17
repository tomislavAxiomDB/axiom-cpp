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
binary=${ycsb_root}/build-axiom/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-96b
log=${result_dir}/load-${record_count}.log
time_log=${result_dir}/load-${record_count}.time
status=${result_dir}/load-${record_count}.status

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
  "${binary}" -db axiom -threads "${threads}" -P "${workload}"
  -p recordcount="${record_count}"
  -p operationcount="${record_count}"
  -p axiom.dbpath="${target}"
  -p axiom.disable_wal=false
  -p axiom.size_tiered=true
  -p axiom.memtable_shards=8
  -p axiom.memtable_bytes=50331648
  -p axiom.memtable_pipeline_budget_bytes=536870912
  -p axiom.memtable_expected_entry_bytes=96
  -p axiom.max_immutable_memtable_sets=1
  -p axiom.adaptive_memtable_bytes=0
  -p axiom.flush_threads=8
  -p axiom.compaction_threads=4
  -p axiom.merge_partitions=2
  -p axiom.k=8
  -p axiom.malloc_trim_interval_ms=1000
  -p axiom.trlmap_governor_fill=0.785
  -p axiom.trlmap_governor_fpr=0.05
  -p axiom.trlmap_governor_poll_ms=100
  -p axiom.routing_sample_ms=1000
  -s -load
)

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\n' \
    "${target}" "${record_count}" "${threads}"
} > "${status}"

{
  printf 'purpose=fresh Axiom foreground and fully-settled load gate\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\n' \
    "${target}" "${record_count}" "${threads}"
  printf 'command='
  printf '%q ' env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
    AXIOM_CMPRD_MAX=1 AXIOM_CMPRD_FG_COMPLETIONS=64 "${command[@]}"
  printf '\n'
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  AXIOM_CMPRD_MAX=1 AXIOM_CMPRD_FG_COMPLETIONS=64 \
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
if [[ ${rc} -ne 0 ]] ||
   ! rg -q "^Load operations\(ops\): ${record_count}$" "${log}" ||
   ! rg -q '^Load cleanup\(sec\):' "${log}" ||
   ! rg -q 'K_FIELD_DRIFT_LEVELS=0' "${log}" ||
   ! rg -q '\[axiom-routing-segpeak\].*fences_included=0' "${log}" ||
   rg -q 'FATAL|status=incomplete|READ-FAILED' "${log}"; then
  gate=FAILED
fi

{
  printf 'state=%s\n' "${gate}"
  printf 'exit=%s\n' "${rc}"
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
