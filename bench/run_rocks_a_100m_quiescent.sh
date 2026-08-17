#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

result_dir=${repo_root}/bench/results/ycsb/rocks-a-100m-quiescent-20260817-v1
target=${repo_root}/build/ycsb-rocks-a-100m-quiescent-20260817-v1
binary=${ycsb_root}/build-rocks/ycsb
workload=${ycsb_root}/workloads/axiom-workloada-96b
log=${result_dir}/run.log
resource=${result_dir}/resources.tsv
status=${result_dir}/run.status

mkdir -p "${result_dir}"
if [[ -e ${status} || -e ${target} ]]; then
  printf 'REFUSED: status or target already exists\n' >&2
  exit 2
fi

printf 'state=RUNNING\nstarted_utc=%s\n' "$(date -u +%FT%TZ)" > "${status}"
{
  printf 'purpose=RocksDB YCSB-A with final background debt quiesced at Cleanup\n'
  printf 'binary=%s\nbinary_sha256=%s\ntarget=%s\n' \
    "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')" "${target}"
  printf 'completion_boundary=WaitForCompact(flush=true,close_db=true)\n'
} > "${log}"
printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tdb_kib\tread_bytes\twrite_bytes\n' \
  > "${resource}"

"${binary}" -db rocksdb -threads 16 -P "${workload}" \
  -p operationcount=100000000 \
  -p rocksdb.dbname="${target}" -p rocksdb.destroy=false \
  -p rocksdb.preset=meta_direct_nocache \
  -p rocksdb.wait_for_compact_on_cleanup=true \
  -p readproportion=0.50 -p updateproportion=0.50 \
  -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
  -p requestdistribution=zipfian -load -run >> "${log}" 2>&1 &
pid=$!
while kill -0 "${pid}" 2>/dev/null; do
  rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "$(date -u +%FT%TZ)" "${pid}" "${rss:-0}" "${anon:-0}" "${file:-0}" \
    "${dbk:-0}" "${readb:-0}" "${writeb:-0}" >> "${resource}"
  sleep 10
done
wait "${pid}"
rc=$?
if [[ ${rc} -eq 0 ]]; then
  printf 'state=COMPLETE\nexit=0\nfinished_utc=%s\n' \
    "$(date -u +%FT%TZ)" > "${status}"
else
  printf 'state=FAILED\nexit=%s\nfinished_utc=%s\n' \
    "${rc}" "$(date -u +%FT%TZ)" > "${status}"
fi
exit "${rc}"
