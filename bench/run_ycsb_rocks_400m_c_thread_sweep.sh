#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
binary=${YCSB_ROCKS_BINARY:-${ycsb_root}/build-rocks/ycsb}
database=${YCSB_ROCKS_DATABASE:-/mnt/nvme1/rocks-runs/turtlekv-128b-400m-20260820T230634Z}
workload=${YCSB_ROCKS_WORKLOAD:-${ycsb_root}/workloads/axiom-turtlekv-128b}
operations=${YCSB_ROCKS_SWEEP_OPERATIONS:-100000000}
threads_list=${YCSB_ROCKS_SWEEP_THREADS:-64 128 192 256}
block_size=${YCSB_ROCKS_BLOCK_SIZE:-8192}
block_align=${YCSB_ROCKS_BLOCK_ALIGN:-false}
max_background_jobs=${YCSB_ROCKS_MAX_BACKGROUND_JOBS:-16}
max_subcompactions=${YCSB_ROCKS_MAX_SUBCOMPACTIONS:-4}
pipelined_write=${YCSB_ROCKS_PIPELINED_WRITE:-true}
write_thread_max_yield_usec=${YCSB_ROCKS_WRITE_THREAD_MAX_YIELD_USEC:-500}
write_thread_slow_yield_usec=${YCSB_ROCKS_WRITE_THREAD_SLOW_YIELD_USEC:-3}
wal_bytes_per_sync=${YCSB_ROCKS_WAL_BYTES_PER_SYNC:-0}
run_tag=${YCSB_ROCKS_SWEEP_TAG:-$(date -u +%Y%m%dT%H%M%SZ)}
result_dir=${YCSB_ROCKS_SWEEP_RESULT_DIR:-${repo_root}/bench/results/ycsb-rocks-400m-c-sweep-${run_tag}}

if [[ ! -x ${binary} || ! -d ${database} ]]; then
  printf 'missing Rocks YCSB binary or database\nbinary=%s\ndatabase=%s\n' \
    "${binary}" "${database}" >&2
  exit 2
fi
if [[ -e ${result_dir}/sweep.status ]]; then
  printf 'REFUSED: status already exists: %s\n' "${result_dir}/sweep.status" >&2
  exit 2
fi
mkdir -p "${result_dir}"

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
repo_diff_sha256=$(git -C "${repo_root}" diff --binary | sha256sum | awk '{print $1}')
binary_sha256=$(sha256sum "${binary}" | awk '{print $1}')

write_sweep_status() {
  local state=$1 current=$2
  {
    printf 'state=%s\ncurrent_threads=%s\nupdated_utc=%s\n' \
      "${state}" "${current}" "$(date -u +%FT%TZ)"
    printf 'database=%s\noperations=%s\nthreads_list=%s\nblock_size=%s\nblock_align=%s\n' \
      "${database}" "${operations}" "${threads_list}" "${block_size}" \
      "${block_align}"
    printf 'repo_commit=%s\nrepo_diff_sha256=%s\nbinary_sha256=%s\n' \
      "${repo_commit}" "${repo_diff_sha256}" "${binary_sha256}"
  } > "${result_dir}/sweep.status"
}

write_sweep_status RUNNING none

for threads in ${threads_list}; do
  log=${result_dir}/C-t${threads}.log
  time_log=${result_dir}/C-t${threads}.time
  iostat_log=${result_dir}/C-t${threads}-iostat.log
  resource=${result_dir}/C-t${threads}-resources.tsv
  status=${result_dir}/C-t${threads}.status
  write_sweep_status RUNNING "${threads}"
  printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tread_bytes\twrite_bytes\n' > "${resource}"
  {
    printf 'state=RUNNING\nstarted_utc=%s\nthreads=%s\noperations=%s\n' \
      "$(date -u +%FT%TZ)" "${threads}" "${operations}"
    printf 'database=%s\nblock_size=%s\n' "${database}" "${block_size}"
  } > "${status}"
  {
    printf 'workload=C record_shape=8-byte-key+120-byte-value records=400000000 operations=%s threads=%s\n' \
      "${operations}" "${threads}"
    printf 'database=%s block_size=%s block_align=%s binary_sha256=%s\ncommand=' \
      "${database}" "${block_size}" "${block_align}" "${binary_sha256}"
    printf '%q ' "${binary}" -db rocksdb -threads "${threads}" -P "${workload}" \
      -p recordcount=400000000 -p operationcount="${operations}" \
      -p readproportion=1 -p updateproportion=0 \
      -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
      -p requestdistribution=zipfian -p measurementtype=hdrhistogram -s -run \
      -p rocksdb.dbname="${database}" -p rocksdb.destroy=false \
      -p rocksdb.preset=meta_direct_nocache -p rocksdb.block_size="${block_size}" \
      -p rocksdb.block_align="${block_align}" \
      -p rocksdb.max_background_jobs="${max_background_jobs}" \
      -p rocksdb.max_subcompactions="${max_subcompactions}" \
      -p rocksdb.enable_pipelined_write="${pipelined_write}" \
      -p rocksdb.write_thread_max_yield_usec="${write_thread_max_yield_usec}" \
      -p rocksdb.write_thread_slow_yield_usec="${write_thread_slow_yield_usec}" \
      -p rocksdb.wal_bytes_per_sync="${wal_bytes_per_sync}" \
      -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true
    printf '\n'
  } > "${log}"

  iostat -y -x -d -m 1 > "${iostat_log}" 2>&1 &
  iostat_pid=$!
  /usr/bin/time -v -o "${time_log}" \
    "${binary}" -db rocksdb -threads "${threads}" -P "${workload}" \
      -p recordcount=400000000 -p operationcount="${operations}" \
      -p readproportion=1 -p updateproportion=0 \
      -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0 \
      -p requestdistribution=zipfian -p measurementtype=hdrhistogram -s -run \
      -p rocksdb.dbname="${database}" -p rocksdb.destroy=false \
      -p rocksdb.preset=meta_direct_nocache -p rocksdb.block_size="${block_size}" \
      -p rocksdb.block_align="${block_align}" \
      -p rocksdb.max_background_jobs="${max_background_jobs}" \
      -p rocksdb.max_subcompactions="${max_subcompactions}" \
      -p rocksdb.enable_pipelined_write="${pipelined_write}" \
      -p rocksdb.write_thread_max_yield_usec="${write_thread_max_yield_usec}" \
      -p rocksdb.write_thread_slow_yield_usec="${write_thread_slow_yield_usec}" \
      -p rocksdb.wal_bytes_per_sync="${wal_bytes_per_sync}" \
      -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true \
      >> "${log}" 2>&1 &
  timer_pid=$!
  pid=
  for _ in $(seq 1 1000); do
    pid=$(pgrep -P "${timer_pid}" | head -1)
    [[ -n ${pid} ]] && break
    kill -0 "${timer_pid}" 2>/dev/null || break
    sleep 0.01
  done
  if [[ -z ${pid} ]]; then
    kill "${iostat_pid}" 2>/dev/null || true
    wait "${iostat_pid}" 2>/dev/null || true
    wait "${timer_pid}"
    exit $?
  fi
  tick=0
  while kill -0 "${pid}" 2>/dev/null; do
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "${pid}" \
      "${rss:-0}" "${anon:-0}" "${file:-0}" "${readb:-0}" "${writeb:-0}" >> "${resource}"
    tick=$((tick + 1))
    if (( tick % 10 == 0 )); then
      printf '[rocks-sweep-progress] threads=%s elapsed=%ss rss_kib=%s\n' \
        "${threads}" "${tick}" "${rss:-0}"
    fi
    sleep 1
  done
  wait "${timer_pid}"
  rc=$?
  kill "${iostat_pid}" 2>/dev/null || true
  wait "${iostat_pid}" 2>/dev/null || true

  run_s=$(awk '/^Run runtime\(sec\):/{print $3}' "${log}" | tail -1)
  cleanup_s=$(awk '/^Run cleanup\(sec\):/{print $3}' "${log}" | tail -1)
  throughput=$(awk '/^Run throughput\(ops\/sec\):/{print $3}' "${log}" | tail -1)
  settled=missing
  if [[ -n ${run_s} && -n ${cleanup_s} ]]; then
    settled=$(awk -v n="${operations}" -v run="${run_s}" -v cleanup="${cleanup_s}" \
      'BEGIN {printf "%.2f", n/(run+cleanup)}')
  fi
  disk=$(awk '$1=="nvme1n1" {n++; r[n]=$2; rb[n]=$3; w[n]=$8; wb[n]=$9; q[n]=$(NF-1); u[n]=$NF} END {first=3; last=n-2; if(last>=first){for(i=first;i<=last;i++){count++; rs+=r[i]; rbs+=rb[i]; ws+=w[i]; wbs+=wb[i]; qs+=q[i]; us+=u[i]; if(u[i]>peak)peak=u[i]} printf "samples=%d read_iops=%.2f read_mib_s=%.2f write_iops=%.2f write_mib_s=%.2f avg_queue=%.2f util_pct=%.2f peak_util_pct=%.2f",count,rs/count,rbs/count,ws/count,wbs/count,qs/count,us/count,peak}}' "${iostat_log}")
  rss_kib=$(awk -F: '/Maximum resident set size/{gsub(/^[[:space:]]+/,"",$2); print $2}' "${time_log}")
  gate=COMPLETE
  if [[ ${rc} -ne 0 ]] || ! grep -Fqx "Run operations(ops): ${operations}" "${log}"; then
    gate=FAILED
  fi
  if grep -Eq 'READ-FAILED.*Count=[1-9]|READ-FAILED.*Operations.*[1-9]' "${log}"; then
    gate=FAILED
  fi
  {
    printf 'state=%s\nexit=%s\nfinished_utc=%s\nthreads=%s\n' \
      "${gate}" "${rc}" "$(date -u +%FT%TZ)" "${threads}"
    printf 'run_seconds=%s\ncleanup_seconds=%s\nthroughput_ops_s=%s\nsettled_ops_s=%s\nmax_rss_kib=%s\n' \
      "${run_s:-missing}" "${cleanup_s:-missing}" "${throughput:-missing}" "${settled}" "${rss_kib:-missing}"
    printf '%s\n' "${disk}"
  } > "${status}"
  printf '[rocks-sweep-result] threads=%s state=%s throughput=%s settled=%s rss_kib=%s %s\n' \
    "${threads}" "${gate}" "${throughput:-missing}" "${settled}" "${rss_kib:-missing}" "${disk}"
  if [[ ${gate} != COMPLETE ]]; then
    write_sweep_status FAILED "${threads}"
    exit 1
  fi
done

write_sweep_status COMPLETE none
printf '[rocks-sweep-complete] result_dir=%s\n' "${result_dir}"
