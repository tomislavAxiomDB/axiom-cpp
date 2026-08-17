#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

target=${repo_root}/build/shutdown-cancel-66m-20260817-v1
result_dir=${repo_root}/bench/results/shutdown-cancel-66m-20260817-v1
binary=${ycsb_root}/build-axiom/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-96b
log=${result_dir}/reopen-check-v4.log
status=${result_dir}/reopen-check-v4.status

if [[ -e ${status} ]]; then
  exit 2
fi
printf 'state=RUNNING\nstarted_utc=%s\n' "$(date -u +%FT%TZ)" > "${status}"
{
  printf 'purpose=reopen rolled-back compaction and issue 1M existing-key reads\n'
  printf 'binary=%s\nbinary_sha256=%s\ntarget=%s\n' \
    "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')" "${target}"
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  "${binary}" -db axiom -threads 16 -P "${workload}" \
  -p recordcount=66000000 -p operationcount=1000000 \
  -p readproportion=1 -p updateproportion=0 \
  -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
  -p requestdistribution=uniform \
  -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
  -p axiom.size_tiered=true \
  -p axiom.memtable_shards=8 -p axiom.memtable_bytes=50331648 \
  -p axiom.memtable_pipeline_budget_bytes=536870912 \
  -p axiom.memtable_expected_entry_bytes=96 \
  -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
  -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
  -p axiom.merge_partitions=2 -p axiom.k=8 \
  -p axiom.malloc_trim_interval_ms=1000 \
  -p axiom.trlmap_governor_fill=0.785 -p axiom.trlmap_governor_fpr=0.05 \
  -p axiom.trlmap_governor_poll_ms=100 -p axiom.routing_sample_ms=100 \
  -run >> "${log}" 2>&1
rc=$?
gate=COMPLETE
gate_failures=none
if [[ ${rc} -ne 0 ]]; then
  gate=FAILED
  gate_failures="benchmark_exit_${rc}"
fi
grep -Fq '[READ-FAILED:' "${log}"
failure_scan_rc=$?
if [[ ${failure_scan_rc} -eq 0 ]]; then
  gate=FAILED
  if [[ ${gate_failures} == none ]]; then
    gate_failures=read_failure_marker_present
  else
    gate_failures+=,read_failure_marker_present
  fi
elif [[ ${failure_scan_rc} -gt 1 ]]; then
  gate=FAILED
  if [[ ${gate_failures} == none ]]; then
    gate_failures=log_failure_scan_error
  else
    gate_failures+=,log_failure_scan_error
  fi
fi
printf 'state=%s\nexit=%s\ngate_failures=%s\nfinished_utc=%s\n' \
  "${gate}" "${rc}" "${gate_failures}" "$(date -u +%FT%TZ)" > "${status}"
if [[ ${gate} != COMPLETE ]]; then
  exit 1
fi
