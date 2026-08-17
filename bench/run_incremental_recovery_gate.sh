#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

if [[ $# -lt 2 || $# -gt 3 ]]; then
  printf 'usage: %s DB_DIRECTORY RECORD_COUNT [RESULT_DIRECTORY]\n' "$0" >&2
  exit 2
fi

target=$1
record_count=$2
result_dir=${3:-${repo_root}/bench/results/incremental-recovery-gate}
binary=${ycsb_root}/build-axiom/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-96b
lsm_k=${AXIOM_GATE_LSM_K:-2}
log=${result_dir}/exact-${record_count}.log
status=${result_dir}/exact-${record_count}.status

mkdir -p "${result_dir}"
if [[ -e ${status} ]]; then
  printf 'refusing to replace existing status: %s\n' "${status}" >&2
  exit 2
fi

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\n' "${target}" "${record_count}"
} > "${status}"

{
  printf 'purpose=exact sequential recovery and unified-K gate\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'target=%s\nrecord_count=%s\nthreads=16\n' \
    "${target}" "${record_count}"
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  "${binary}" -db axiom -threads 16 -P "${workload}" \
  -p recordcount="${record_count}" -p operationcount="${record_count}" \
  -p readproportion=1 -p updateproportion=0 \
  -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
  -p requestdistribution=sequential \
  -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
  -p axiom.size_tiered=true \
  -p axiom.memtable_shards=8 -p axiom.memtable_bytes=67108864 \
  -p axiom.memtable_pipeline_budget_bytes=268435456 \
  -p axiom.memtable_expected_entry_bytes=96 \
  -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
  -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
  -p axiom.merge_partitions=2 -p axiom.k="${lsm_k}" \
  -p axiom.trlmap_governor_fill=0.785 \
  -p axiom.trlmap_governor_fpr=0.05 \
  -p axiom.trlmap_governor_poll_ms=50 \
  -p axiom.routing_sample_ms=50 -s -run >> "${log}" 2>&1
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
grep -Fq '[READ-FAILED:' "${log}"
failure_scan_rc=$?
if [[ ${failure_scan_rc} -eq 0 ]]; then
  add_gate_failure read_failure_marker_present
elif [[ ${failure_scan_rc} -gt 1 ]]; then
  add_gate_failure log_failure_scan_error
fi
if ! grep -Fqx "Run operations(ops): ${record_count}" "${log}"; then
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
