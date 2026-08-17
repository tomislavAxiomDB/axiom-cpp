#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

# Follow-up to the 8 KiB Rocks C arm in matrix-100m-current.  Everything is
# held constant except rocksdb.block_size=4096.  Wait for the allocator A/B so
# this direct-I/O run has exclusive use of the benchmark device.
prereq_status=${repo_root}/bench/results/ycsb/allocator-ab-100m-20260817/allocator-ab.status
result_dir=${repo_root}/bench/results/ycsb/rocks-4k-100m-c-20260817
status_file=${result_dir}/rocks-4k.status
build_dir=${ycsb_root}/build-rocks-4k-100m-c-20260817
binary=${build_dir}/ycsb
target=${repo_root}/build/ycsb-rocks-4k-100m-C-v1
workload=${ycsb_root}/workloads/axiom-workloada-96b
records=100000000
operations=100000000
threads=16

mkdir -p "${result_dir}"
if [[ -e ${status_file} ]]; then
  printf 'REFUSED: status already exists: %s\n' "${status_file}" >&2
  exit 2
fi
if [[ -e ${target} ]]; then
  printf 'state=REFUSED\ndetail=database path already exists: %s\n' \
    "${target}" > "${status_file}"
  exit 2
fi

write_status() {
  local state=$1 detail=$2
  printf 'state=%s\ndetail=%s\nupdated_utc=%s\n' \
    "${state}" "${detail}" "$(date -u +%FT%TZ)" > "${status_file}"
}

write_status WAITING "waiting for ${prereq_status}"
while true; do
  prereq_state=$(awk -F= '$1 == "state" {print $2; exit}' "${prereq_status}" 2>/dev/null)
  case "${prereq_state}" in
    COMPLETE|FAILED|BLOCKED|REFUSED) break ;;
  esac
  sleep 30
done

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)
rocks_source_sha256=$(sha256sum "${ycsb_root}/core/ycsbc.cc" \
  "${ycsb_root}/rocksdb/rocksdb_db.cc" | sha256sum | awk '{print $1}')

write_status BUILDING "configure and build Rocks 4 KiB binary"
build_log=${result_dir}/build.log
{
  printf 'repo_commit=%s\nycsb_commit=%s\nrocks_source_sha256=%s\n' \
    "${repo_commit}" "${ycsb_commit}" "${rocks_source_sha256}"
  printf 'single_variable=rocksdb.block_size baseline=8192 treatment=4096\n'
} > "${build_log}"
cmake -S "${ycsb_root}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release \
  -DBIND_AXIOM=OFF -DBIND_ROCKSDB=ON -DBIND_SPLINTERDB=OFF \
  >> "${build_log}" 2>&1
rc=$?
if [[ ${rc} -ne 0 ]]; then
  write_status FAILED "cmake configure rc=${rc}"
  exit "${rc}"
fi
cmake --build "${build_dir}" --target ycsb -j8 >> "${build_log}" 2>&1
rc=$?
if [[ ${rc} -ne 0 ]]; then
  write_status FAILED "build rc=${rc}"
  exit "${rc}"
fi
{
  printf 'binary=%s\nbinary_sha256=%s\n' \
    "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')"
  ldd "${binary}"
} >> "${build_log}"

resource=${result_dir}/resources.tsv
log=${result_dir}/run.log
printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tdb_kib\tread_bytes\twrite_bytes\tfs_avail_bytes\n' > "${resource}"
{
  printf 'repo_commit=%s\nycsb_commit=%s\nrocks_source_sha256=%s\n' \
    "${repo_commit}" "${ycsb_commit}" "${rocks_source_sha256}"
  printf 'binary=%s\nbinary_sha256=%s\ntarget=%s\n' \
    "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')" "${target}"
  printf 'records=%s operations=%s threads=%s block_size=4096 started_utc=%s\n' \
    "${records}" "${operations}" "${threads}" "$(date -u +%FT%TZ)"
  printf 'baseline_8k_log=%s\n' \
    "${repo_root}/bench/results/ycsb/matrix-100m-current/ROCKS.log"
  printf 'command='
  printf '%q ' "${binary}" -db rocksdb -threads "${threads}" -P "${workload}" \
    -p rocksdb.dbname="${target}" -p rocksdb.destroy=false \
    -p rocksdb.preset=meta_direct_nocache -p rocksdb.block_size=4096 \
    -p recordcount="${records}" -p operationcount="${operations}" \
    -p readproportion=1 -p updateproportion=0 \
    -p readmodifywriteproportion=0 -p insertproportion=0 \
    -p scanproportion=0 -p requestdistribution=zipfian -load -run
  printf '\n'
} > "${log}"

write_status RUNNING "100M load + 100M Workload C, 4 KiB blocks"
"${binary}" -db rocksdb -threads "${threads}" -P "${workload}" \
  -p rocksdb.dbname="${target}" -p rocksdb.destroy=false \
  -p rocksdb.preset=meta_direct_nocache -p rocksdb.block_size=4096 \
  -p recordcount="${records}" -p operationcount="${operations}" \
  -p readproportion=1 -p updateproportion=0 \
  -p readmodifywriteproportion=0 -p insertproportion=0 \
  -p scanproportion=0 -p requestdistribution=zipfian -load -run \
  >> "${log}" 2>&1 &
pid=$!
while kill -0 "${pid}" 2>/dev/null; do
  rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
  anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
  file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
  vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
  readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null)
  writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null)
  dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
  avail=$(df -B1 --output=avail /root | tail -n 1 | tr -d ' ')
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "$(date -u +%FT%TZ)" "${pid}" "${rss:-0}" "${anon:-0}" "${file:-0}" \
    "${vms:-0}" "${dbk:-0}" "${readb:-0}" "${writeb:-0}" "${avail:-0}" \
    >> "${resource}"
  sleep 10
done
wait "${pid}"
rc=$?
{
  printf 'phase_exit=%s finished_utc=%s\n' "${rc}" "$(date -u +%FT%TZ)"
  du -sh "${target}" 2>/dev/null || true
  awk -F '\t' 'NR > 1 {
    if ($3 > max_rss) max_rss=$3;
    if ($8 > max_read) max_read=$8;
    if (min_read == 0 || $8 < min_read) min_read=$8
  } END {
    printf "resource_summary peak_rss_kib=%d observed_read_bytes_delta=%d\n",
           max_rss, max_read-min_read
  }' "${resource}"
} >> "${log}"
if [[ ${rc} -ne 0 ]]; then
  write_status FAILED "benchmark rc=${rc}"
  exit "${rc}"
fi

write_status COMPLETE "4 KiB Rocks C complete; database retained"
exit 0
