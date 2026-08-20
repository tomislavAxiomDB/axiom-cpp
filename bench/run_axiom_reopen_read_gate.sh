#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

if [[ $# -ne 4 ]]; then
  printf 'usage: %s DB_DIRECTORY RECORD_COUNT READ_OPERATIONS RESULT_DIRECTORY\n' "$0" >&2
  exit 2
fi

target=$1
record_count=$2
read_operations=$3
result_dir=$4
binary=${ycsb_root}/build-axiom/ycsb
workload=${AXIOM_YCSB_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-96b}
memtable_expected_entry_bytes=${AXIOM_MEMTABLE_EXPECTED_ENTRY_BYTES:-96}
log=${result_dir}/reopen-${read_operations}.log
status=${result_dir}/reopen-${read_operations}.status

mkdir -p "${result_dir}"
if [[ ! -f ${workload} ]]; then
  printf 'missing YCSB workload: %s\n' "${workload}" >&2
  exit 2
fi
if [[ ! ${memtable_expected_entry_bytes} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid expected memtable entry size: %s\n' \
    "${memtable_expected_entry_bytes}" >&2
  exit 2
fi
if [[ -e ${status} ]]; then
  printf 'refusing to replace existing status: %s\n' "${status}" >&2
  exit 2
fi

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'target=%s\nrecord_count=%s\nread_operations=%s\n' \
    "${target}" "${record_count}" "${read_operations}"
  printf 'workload=%s\nmemtable_expected_entry_bytes=%s\n' \
    "${workload}" "${memtable_expected_entry_bytes}"
} > "${status}"

{
  printf 'purpose=reopen persisted routing and sample existing keys\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nread_operations=%s\n' \
    "${target}" "${record_count}" "${read_operations}"
  printf 'workload=%s\nmemtable_expected_entry_bytes=%s\n' \
    "${workload}" "${memtable_expected_entry_bytes}"
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  "${binary}" -db axiom -threads 16 -P "${workload}" \
  -p recordcount="${record_count}" -p operationcount="${read_operations}" \
  -p readproportion=1 -p updateproportion=0 \
  -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
  -p requestdistribution=uniform \
  -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
  -p axiom.size_tiered=true \
  -p axiom.memtable_shards=8 -p axiom.memtable_bytes=50331648 \
  -p axiom.memtable_pipeline_budget_bytes=536870912 \
  -p axiom.memtable_expected_entry_bytes="${memtable_expected_entry_bytes}" \
  -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
  -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
  -p axiom.merge_partitions=2 -p axiom.k=8 \
  -p axiom.trlmap_governor_fill=0.785 \
  -p axiom.trlmap_governor_fpr=0.05 \
  -p axiom.trlmap_governor_poll_ms=100 \
  -p axiom.routing_sample_ms=250 -s -run >> "${log}" 2>&1
rc=$?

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
if grep -Fq '[READ-FAILED:' "${log}"; then
  add_gate_failure read_failure_marker_present
fi
if ! grep -Fqx "Run operations(ops): ${read_operations}" "${log}"; then
  add_gate_failure operation_count_missing_or_wrong
fi
if ! grep -Fq 'K_FIELD_DRIFT_LEVELS=0' "${log}"; then
  add_gate_failure k_field_drift_check_missing_or_failed
fi
if ! grep -Eq '\[axiom-routing-segpeak\].*fences_included=0' "${log}"; then
  add_gate_failure segpeak_fence_accounting_missing_or_failed
fi

{
  printf 'state=%s\n' "${gate}"
  printf 'exit=%s\n' "${rc}"
  printf 'gate_failures=%s\n' "${gate_failures}"
  printf 'finished_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'log=%s\n' "${log}"
} > "${status}"

if [[ ${gate} != COMPLETE ]]; then
  exit 1
fi
