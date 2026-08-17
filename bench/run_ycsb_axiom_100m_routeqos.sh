#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

run_id="axiom-100m-t16-routeqos-adaptive64"
db_dir="${repo_root}/build/ycsb-${run_id}-v1"
result_dir="${repo_root}/bench/results/ycsb"
log_file="${result_dir}/${run_id}.log"
resource_file="${result_dir}/${run_id}-resources.tsv"
status_file="${result_dir}/${run_id}.status"
workload="${ycsb_root}/workloads/axiom-workloada-96b"
ycsb="${ycsb_root}/build-axiom/ycsb"

mkdir -p "${result_dir}"
if [[ -e "${db_dir}" ]]; then
  printf 'REFUSED: database path already exists: %s\n' "${db_dir}" > "${status_file}"
  exit 2
fi

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'db_dir=%s\n' "${db_dir}"
  printf 'log_file=%s\n' "${log_file}"
  printf 'resource_file=%s\n' "${resource_file}"
} > "${status_file}"

{
  printf 'benchmark=%s\n' "${run_id}"
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'logical_records=100000000 logical_operations=100000000 clients=16 value_bytes=72 key_bytes=24\n'
  printf 'axiom_wal=enabled memtable_shards=auto(8_on_this_host) memtable_bytes_per_shard=67108864 adaptive=enabled\n'
  printf 'flush_threads=8 compaction_threads=4 merge_partitions=2 k=8 size_tiered=true cmprd_max=1 cmprd_fg_completions=64 malloc_arena_max=2\n'
  printf 'filesystem_before: '
  df -B1 --output=size,used,avail,pcent /root | tail -n 1
  printf '\n'
} > "${log_file}"

MALLOC_ARENA_MAX=2 AXIOM_CMPRD_MAX=1 AXIOM_CMPRD_FG_COMPLETIONS=64 \
  "${ycsb}" -db axiom -threads 16 -P "${workload}" \
  -p axiom.dbpath="${db_dir}" \
  -p axiom.disable_wal=false \
  -p axiom.memtable_shards=0 \
  -p axiom.memtable_bytes=67108864 \
  -p axiom.memtable_pipeline_budget_bytes=536870912 \
  -p axiom.adaptive_memtable_bytes=0 \
  -p axiom.flush_threads=8 \
  -p axiom.compaction_threads=4 \
  -p axiom.merge_partitions=2 \
  -p axiom.k=8 \
  -load -run >> "${log_file}" 2>&1 &
ycsb_pid=$!

printf 'utc\tphase_pid\trss_kib\tvmsize_kib\tdb_kib\tfs_avail_bytes\n' > "${resource_file}"
while kill -0 "${ycsb_pid}" 2>/dev/null; do
  rss_kib=$(awk '/^VmRSS:/ {print $2}' "/proc/${ycsb_pid}/status" 2>/dev/null || printf 0)
  vmsize_kib=$(awk '/^VmSize:/ {print $2}' "/proc/${ycsb_pid}/status" 2>/dev/null || printf 0)
  db_kib=$(du -sk "${db_dir}" 2>/dev/null | awk '{print $1}')
  fs_avail=$(df -B1 --output=avail /root | tail -n 1 | tr -d ' ')
  printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "${ycsb_pid}" \
    "${rss_kib:-0}" "${vmsize_kib:-0}" "${db_kib:-0}" "${fs_avail:-0}" >> "${resource_file}"
  sleep 10
done

wait "${ycsb_pid}"
rc=$?
{
  printf '\nexit_code=%s\n' "${rc}"
  printf 'finished_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'database_size: '
  du -sh "${db_dir}" 2>/dev/null || true
  printf 'filesystem_after: '
  df -B1 --output=size,used,avail,pcent /root | tail -n 1
} >> "${log_file}"

{
  if [[ "${rc}" -eq 0 ]]; then printf 'state=COMPLETE\n'; else printf 'state=FAILED\n'; fi
  printf 'exit_code=%s\n' "${rc}"
  printf 'finished_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'db_dir=%s\n' "${db_dir}"
  printf 'log_file=%s\n' "${log_file}"
  printf 'resource_file=%s\n' "${resource_file}"
} > "${status_file}"
exit "${rc}"
