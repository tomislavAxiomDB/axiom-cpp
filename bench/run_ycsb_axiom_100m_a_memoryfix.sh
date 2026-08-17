#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

result_dir=${repo_root}/bench/results/ycsb/axiom-a-100m-20260817-memoryfix-v1
target=${repo_root}/build/ycsb-axiom-a-100m-20260817-memoryfix-v1
binary=${ycsb_root}/build-axiom/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-96b
status=${result_dir}/status
log=${result_dir}/run.log
resources=${result_dir}/resources.tsv

mkdir -p "${result_dir}"
if [[ -e ${target} || -e ${status} ]]; then
  printf 'state=REFUSED\ntarget=%s\n' "${target}" > "${status}"
  exit 2
fi
if pgrep -x ycsb > "${result_dir}/process-gate.log"; then
  printf 'state=BLOCKED\ndetail=another ycsb process is active\n' > "${status}"
  exit 3
fi

printf 'state=RUNNING\nstarted_utc=%s\n' "$(date -u +%FT%TZ)" > "${status}"
printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tdb_kib\tread_bytes\twrite_bytes\n' > "${resources}"
{
  printf 'binary=%s\nbinary_sha256=%s\ntarget=%s\n' \
    "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')" "${target}"
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'method=fresh-load-then-workload-a-same-process\n'
  printf 'threads=16 records=100000000 operations=100000000 read=0.50 update=0.50 distribution=zipfian\n'
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_CMPRD_MAX=1 \
  AXIOM_CMPRD_FG_COMPLETIONS=64 \
  "${binary}" -db axiom -threads 16 -P "${workload}" \
  -p recordcount=100000000 -p operationcount=100000000 \
  -p readproportion=0.50 -p updateproportion=0.50 \
  -p readmodifywriteproportion=0 -p insertproportion=0 \
  -p scanproportion=0 -p requestdistribution=zipfian \
  -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
  -p axiom.memtable_shards=8 -p axiom.memtable_bytes=50331648 \
  -p axiom.memtable_pipeline_budget_bytes=536870912 \
  -p axiom.memtable_expected_entry_bytes=96 \
  -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
  -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
  -p axiom.merge_partitions=2 -p axiom.k=8 \
  -p axiom.malloc_trim_interval_ms=1000 \
  -p axiom.trlmap_governor_fill=0.785 -p axiom.trlmap_governor_fpr=0.05 \
  -p axiom.trlmap_governor_poll_ms=100 -p axiom.routing_sample_ms=100 \
  -load -run >> "${log}" 2>&1 &
pid=$!
peak=0
while kill -0 "${pid}" 2>/dev/null; do
  rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
  readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "$(date -u +%FT%TZ)" "${pid}" "${rss:-0}" "${anon:-0}" "${file:-0}" \
    "${vms:-0}" "${dbk:-0}" "${readb:-0}" "${writeb:-0}" >> "${resources}"
  if (( ${rss:-0} > peak )); then peak=${rss:-0}; fi
  sleep 1
done
wait "${pid}"
rc=$?
printf 'exit=%s\nfinished_utc=%s\npeak_rss_kib=%s\n' \
  "${rc}" "$(date -u +%FT%TZ)" "${peak}" >> "${log}"
if [[ ${rc} -eq 0 ]]; then
  printf 'state=COMPLETE\nfinished_utc=%s\npeak_rss_kib=%s\n' \
    "$(date -u +%FT%TZ)" "${peak}" > "${status}"
else
  printf 'state=FAILED\nexit=%s\nfinished_utc=%s\n' \
    "${rc}" "$(date -u +%FT%TZ)" > "${status}"
fi
exit "${rc}"
