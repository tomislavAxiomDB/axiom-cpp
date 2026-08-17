#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

result_dir=${repo_root}/bench/results/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-500m-96b
rocks_db=${repo_root}/build/ycsb-rocks-500m-t16-meta-direct-v1
splinter_db=${repo_root}/build/ycsb-splinter-500m-t8-direct-1g-v1.db
rocks_log=${result_dir}/rocks-500m-t16-meta-direct.log
splinter_log=${result_dir}/splinter-500m-t8-direct-1g.log
rocks_resources=${result_dir}/rocks-500m-t16-meta-direct-resources.tsv
splinter_resources=${result_dir}/splinter-500m-t8-direct-1g-resources.tsv
status_file=${result_dir}/competitors-500m.status

mkdir -p "${result_dir}"
for path in "${rocks_db}" "${splinter_db}"; do
  if [[ -e "${path}" ]]; then
    printf 'state=REFUSED\nexisting_path=%s\n' "${path}" > "${status_file}"
    exit 2
  fi
done

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)
{
  printf 'state=RUNNING\nphase=ROCKS\nstarted_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'repo_commit=%s\nycsb_commit=%s\n' "${repo_commit}" "${ycsb_commit}"
  printf 'rocks_db=%s\nsplinter_db=%s\n' "${rocks_db}" "${splinter_db}"
} > "${status_file}"

monitor_pid() {
  local pid=$1 target=$2 output=$3
  printf 'utc\tpid\trss_kib\tvmsize_kib\tdb_kib\tfs_avail_bytes\n' > "${output}"
  while kill -0 "${pid}" 2>/dev/null; do
    local rss vms dbk avail
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
    avail=$(df -B1 --output=avail /root | tail -n 1 | tr -d ' ')
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "${pid}" \
      "${rss:-0}" "${vms:-0}" "${dbk:-0}" "${avail:-0}" >> "${output}"
    sleep 10
  done
}

{
  printf 'benchmark=rocks-500m-t16-meta-direct\nstarted_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'repo_commit=%s ycsb_commit=%s\n' "${repo_commit}" "${ycsb_commit}"
  printf 'records=500000000 operations=500000000 clients=16 key_bytes=24 value_bytes=72\n'
  printf 'preset=meta_direct_nocache wal=enabled compression=none\n'
  printf 'filesystem_before: '
  df -B1 --output=size,used,avail,pcent /root | tail -n 1
} > "${rocks_log}"

${ycsb_root}/build-rocks/ycsb -db rocksdb -threads 16 -P "${workload}" \
  -p rocksdb.dbname="${rocks_db}" \
  -p rocksdb.destroy=false \
  -p rocksdb.preset=meta_direct_nocache \
  -load -run >> "${rocks_log}" 2>&1 &
rocks_pid=$!
monitor_pid "${rocks_pid}" "${rocks_db}" "${rocks_resources}"
wait "${rocks_pid}"
rocks_rc=$?
{
  printf '\nexit_code=%s\nfinished_utc=%s\n' "${rocks_rc}" "$(date -u +%FT%TZ)"
  printf 'database_size: '; du -sh "${rocks_db}" 2>/dev/null || true
  printf 'filesystem_after: '; df -B1 --output=size,used,avail,pcent /root | tail -n 1
} >> "${rocks_log}"
if [[ "${rocks_rc}" -ne 0 ]]; then
  printf 'state=FAILED\nphase=ROCKS\nexit_code=%s\n' "${rocks_rc}" > "${status_file}"
  exit "${rocks_rc}"
fi

# Capture settled whole-tree Bloom behavior before reclaiming the database.
if [[ -x ${repo_root}/build/rocks_fpr_probe ]]; then
  "${repo_root}/build/rocks_fpr_probe" --db "${rocks_db}" --probes 1000000 \
    --threads 16 >> "${rocks_log}" 2>&1
  printf 'rocks_fpr_probe_exit=%s\n' "$?" >> "${rocks_log}"
fi

# The Splinter file reserves its configured capacity.  Preserve Rocks logs and
# telemetry, then reclaim only its completed DB payload before the next arm.
rm -rf "${rocks_db}"

{
  printf 'state=RUNNING\nphase=SPLINTER\nstarted_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'repo_commit=%s\nycsb_commit=%s\n' "${repo_commit}" "${ycsb_commit}"
  printf 'splinter_db=%s\n' "${splinter_db}"
} > "${status_file}"
{
  printf 'benchmark=splinter-500m-t8-direct-1g\nstarted_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'repo_commit=%s ycsb_commit=%s\n' "${repo_commit}" "${ycsb_commit}"
  printf 'records=500000000 operations=500000000 clients=8 key_bytes=24 value_bytes=72\n'
  printf 'direct=1 wal=enabled cache_mb=1024 checkpoint_mb=1024 disk_gb=128 page_kb=4 extent_kb=128 memtable_mb=24 fanout=8 io_qd=256\n'
  printf 'filesystem_before: '
  df -B1 --output=size,used,avail,pcent /root | tail -n 1
} > "${splinter_log}"

${ycsb_root}/build-splinter/ycsb -db splinterdb -threads 8 -P "${workload}" \
  -p splinterdb.dbpath="${splinter_db}" \
  -p splinterdb.direct=true \
  -p splinterdb.use_log=true \
  -p splinterdb.cache_mb=1024 \
  -p splinterdb.checkpoint_mb=1024 \
  -p splinterdb.disk_gb=128 \
  -p splinterdb.page_kb=4 \
  -p splinterdb.extent_kb=128 \
  -p splinterdb.memtable_mb=24 \
  -p splinterdb.fanout=8 \
  -p splinterdb.io_qd=256 \
  -p splinterdb.filter_hash_bits=26 \
  -load -run >> "${splinter_log}" 2>&1 &
splinter_pid=$!
monitor_pid "${splinter_pid}" "${splinter_db}" "${splinter_resources}"
wait "${splinter_pid}"
splinter_rc=$?
{
  printf '\nexit_code=%s\nfinished_utc=%s\n' "${splinter_rc}" "$(date -u +%FT%TZ)"
  printf 'database_size: '; du -sh "${splinter_db}" 2>/dev/null || true
  printf 'filesystem_after: '; df -B1 --output=size,used,avail,pcent /root | tail -n 1
} >> "${splinter_log}"

{
  if [[ "${splinter_rc}" -eq 0 ]]; then printf 'state=COMPLETE\n'; else printf 'state=FAILED\n'; fi
  printf 'phase=SPLINTER\nexit_code=%s\nfinished_utc=%s\n' \
    "${splinter_rc}" "$(date -u +%FT%TZ)"
  printf 'rocks_log=%s\nsplinter_log=%s\n' "${rocks_log}" "${splinter_log}"
} > "${status_file}"
exit "${splinter_rc}"
