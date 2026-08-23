#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
binary=${YCSB_ROCKS_BINARY:-${ycsb_root}/build-rocks/ycsb}
workload=${YCSB_ROCKS_WORKLOAD:-${ycsb_root}/workloads/axiom-turtlekv-128b}
records=${YCSB_ROCKS_RECORDS:-400000000}
operations=${YCSB_ROCKS_OPERATIONS:-100000000}
load_threads=${YCSB_ROCKS_LOAD_THREADS:-16}
run_threads=${YCSB_ROCKS_RUN_THREADS:-96}
run_tag=${YCSB_ROCKS_RUN_TAG:-$(date -u +%Y%m%dT%H%M%SZ)}
database=${YCSB_ROCKS_DATABASE:-/mnt/nvme1/rocks-runs/ycsb-rocks-${records}-load-t${load_threads}-run-c-t${run_threads}-${run_tag}}
result_dir=${YCSB_ROCKS_RESULT_DIR:-${repo_root}/bench/results/ycsb-rocks-${records}-load-t${load_threads}-run-c-t${run_threads}-${run_tag}}
device=${YCSB_ROCKS_IOSTAT_DEVICE:-nvme1n1}

block_size=${YCSB_ROCKS_BLOCK_SIZE:-4096}
block_align=${YCSB_ROCKS_BLOCK_ALIGN:-true}
max_background_jobs=${YCSB_ROCKS_MAX_BACKGROUND_JOBS:-16}
max_subcompactions=${YCSB_ROCKS_MAX_SUBCOMPACTIONS:-4}
pipelined_write=${YCSB_ROCKS_PIPELINED_WRITE:-true}
write_thread_max_yield_usec=${YCSB_ROCKS_WRITE_THREAD_MAX_YIELD_USEC:-500}
write_thread_slow_yield_usec=${YCSB_ROCKS_WRITE_THREAD_SLOW_YIELD_USEC:-3}
wal_bytes_per_sync=${YCSB_ROCKS_WAL_BYTES_PER_SYNC:-0}

log=${result_dir}/load-run-C.log
time_log=${result_dir}/load-run-C.time
iostat_log=${result_dir}/load-run-C.iostat
resource_log=${result_dir}/load-run-C-resources.tsv
status=${result_dir}/load-run-C.status

if [[ ! -x ${binary} || ! -f ${workload} ]]; then
  printf 'missing binary or workload\nbinary=%s\nworkload=%s\n' \
    "${binary}" "${workload}" >&2
  exit 2
fi
if [[ -e ${database} ]]; then
  printf 'refusing non-fresh target: %s\n' "${database}" >&2
  exit 2
fi
if [[ -e ${status} ]]; then
  printf 'refusing existing status: %s\n' "${status}" >&2
  exit 2
fi
available_bytes=$(df -B1 --output=avail /mnt/nvme1 | tail -n 1 | tr -d ' ')
if (( available_bytes < 85899345920 )); then
  printf 'less than 80 GiB available on /mnt/nvme1: %s bytes\n' \
    "${available_bytes}" >&2
  exit 2
fi

mkdir -p "${result_dir}"
repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
repo_diff_sha256=$(git -C "${repo_root}" diff --binary | sha256sum | awk '{print $1}')
binary_sha256=$(sha256sum "${binary}" | awk '{print $1}')

command=(
  "${binary}" -db rocksdb -threads "${run_threads}" -P "${workload}"
  -p loadthreadcount="${load_threads}" -p runthreadcount="${run_threads}"
  -p recordcount="${records}" -p operationcount="${operations}"
  -p readproportion=1 -p updateproportion=0
  -p readmodifywriteproportion=0 -p insertproportion=0 -p scanproportion=0
  -p requestdistribution=zipfian -p measurementtype=hdrhistogram -s
  -p rocksdb.dbname="${database}" -p rocksdb.destroy=false
  -p rocksdb.preset=meta_direct_nocache
  -p rocksdb.block_size="${block_size}" -p rocksdb.block_align="${block_align}"
  -p rocksdb.max_background_jobs="${max_background_jobs}"
  -p rocksdb.max_subcompactions="${max_subcompactions}"
  -p rocksdb.enable_pipelined_write="${pipelined_write}"
  -p rocksdb.write_thread_max_yield_usec="${write_thread_max_yield_usec}"
  -p rocksdb.write_thread_slow_yield_usec="${write_thread_slow_yield_usec}"
  -p rocksdb.wal_bytes_per_sync="${wal_bytes_per_sync}"
  -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true
  -load -run
)

{
  printf 'state=RUNNING\nstarted_utc=%s\ndatabase=%s\n' \
    "$(date -u +%FT%TZ)" "${database}"
  printf 'records=%s\noperations=%s\nload_threads=%s\nrun_threads=%s\n' \
    "${records}" "${operations}" "${load_threads}" "${run_threads}"
  printf 'lifecycle=same-process-load-immediately-followed-by-run\n'
  printf 'result_dir=%s\n' "${result_dir}"
} > "${status}"
{
  printf 'workload=C record_shape=8-byte-key+120-byte-value records=%s operations=%s load_threads=%s run_threads=%s\n' \
    "${records}" "${operations}" "${load_threads}" "${run_threads}"
  printf 'lifecycle=same-process-load-immediately-followed-by-run\n'
  printf 'database=%s block_size=%s block_align=%s binary_sha256=%s\n' \
    "${database}" "${block_size}" "${block_align}" "${binary_sha256}"
  printf 'repo_commit=%s repo_diff_sha256=%s\ncommand=' \
    "${repo_commit}" "${repo_diff_sha256}"
  printf '%q ' "${command[@]}"
  printf '\n'
} > "${log}"
printf 'utc\tpid\trss_kib\trss_anon_kib\trss_file_kib\tdb_kib\tread_bytes\twrite_bytes\tfs_avail_bytes\n' \
  > "${resource_log}"

iostat -y -x -d -m 1 > "${iostat_log}" 2>&1 &
iostat_pid=$!
/usr/bin/time -v -o "${time_log}" "${command[@]}" >> "${log}" 2>&1 &
timer_pid=$!
pid=
for _ in $(seq 1 1000); do
  pid=$(pgrep -P "${timer_pid}" | head -1)
  [[ -n ${pid} ]] && break
  kill -0 "${timer_pid}" 2>/dev/null || break
  sleep 0.01
done
if [[ -z ${pid} ]]; then
  wait "${timer_pid}"
  rc=$?
  kill "${iostat_pid}" 2>/dev/null || true
  wait "${iostat_pid}" 2>/dev/null || true
  printf 'benchmark child unavailable; timer exit=%s\n' "${rc}" >&2
  exit "${rc}"
fi

tick=0
while kill -0 "${pid}" 2>/dev/null; do
  rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
  read_bytes=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  write_bytes=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
  db_kib=$(du -sk "${database}" 2>/dev/null | awk '{print $1}')
  fs_avail=$(df -B1 --output=avail /mnt/nvme1 | tail -n 1 | tr -d ' ')
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "$(date -u +%FT%TZ)" "${pid}" "${rss:-0}" "${anon:-0}" "${file:-0}" \
    "${db_kib:-0}" "${read_bytes:-0}" "${write_bytes:-0}" "${fs_avail}" \
    >> "${resource_log}"
  tick=$((tick + 1))
  if (( tick % 6 == 0 )); then
    latest_phase=$(tail -n 80 "${log}" | awk \
      '/^Load runtime\(sec\):/{phase="run"} /^Run runtime\(sec\):/{phase="cleanup"} END{print phase}')
    printf '[rocks-load-run-progress] elapsed=%ss phase=%s rss_kib=%s db_kib=%s\n' \
      "$((tick * 5))" "${latest_phase:-load}" "${rss:-0}" "${db_kib:-0}"
  fi
  sleep 5
done

wait "${timer_pid}"
rc=$?
kill "${iostat_pid}" 2>/dev/null || true
wait "${iostat_pid}" 2>/dev/null || true

load_seconds=$(awk '/^Load runtime\(sec\):/{print $3}' "${log}" | tail -1)
load_ops=$(awk '/^Load operations\(ops\):/{print $3}' "${log}" | tail -1)
load_throughput=$(awk '/^Load throughput\(ops\/sec\):/{print $3}' "${log}" | tail -1)
run_seconds=$(awk '/^Run runtime\(sec\):/{print $3}' "${log}" | tail -1)
run_ops=$(awk '/^Run operations\(ops\):/{print $3}' "${log}" | tail -1)
run_throughput=$(awk '/^Run throughput\(ops\/sec\):/{print $3}' "${log}" | tail -1)
cleanup_seconds=$(awk '/^Run cleanup\(sec\):/{print $3}' "${log}" | tail -1)
settled_throughput=missing
if [[ -n ${run_seconds} && -n ${cleanup_seconds} ]]; then
  settled_throughput=$(awk -v n="${operations}" -v run="${run_seconds}" \
    -v cleanup="${cleanup_seconds}" 'BEGIN {printf "%.2f", n/(run+cleanup)}')
fi

disk_all=$(awk -v dev="${device}" '$1==dev {n++; u+=$NF; if($NF>peak)peak=$NF} END {if(n) printf "samples=%d avg_util_pct=%.2f peak_util_pct=%.2f",n,u/n,peak}' "${iostat_log}")
disk_run=$(awk -v dev="${device}" -v loadsec="${load_seconds:-0}" -v runsec="${run_seconds:-0}" '
  $1==dev {
    sample++
    first=int(loadsec)+3
    last=int(loadsec+runsec)-2
    if (sample >= first && sample <= last) {
      n++; riops+=$2; rmib+=$3; rawait+=$6
      wiops+=$8; wmib+=$9; wawait+=$12
      queue+=$(NF-1); util+=$NF; if($NF>peak)peak=$NF
    }
  }
  END {if(n) printf "samples=%d read_iops=%.2f read_mib_s=%.2f read_await_ms=%.3f write_iops=%.2f write_mib_s=%.2f write_await_ms=%.3f avg_queue=%.2f util_pct=%.2f peak_util_pct=%.2f",n,riops/n,rmib/n,rawait/n,wiops/n,wmib/n,wawait/n,queue/n,util/n,peak}
' "${iostat_log}")
max_rss_kib=$(awk -F: '/Maximum resident set size/{gsub(/^[[:space:]]+/,"",$2); print $2}' "${time_log}")
db_kib=$(du -sk "${database}" 2>/dev/null | awk '{print $1}')

gate=COMPLETE
reason=none
if [[ ${rc} -ne 0 ]]; then gate=FAILED; reason=benchmark_exit_${rc}; fi
if [[ ${load_ops:-missing} != "${records}" ]]; then gate=FAILED; reason=load_count; fi
if [[ ${run_ops:-missing} != "${operations}" ]]; then gate=FAILED; reason=run_count; fi
if ! grep -Eq '\[rocksdb\] WaitForCompact.*status=OK' "${log}"; then
  gate=FAILED
  reason=cleanup_wait_for_compact
fi
{
  printf 'state=%s\nreason=%s\nexit=%s\nfinished_utc=%s\n' \
    "${gate}" "${reason}" "${rc}" "$(date -u +%FT%TZ)"
  printf 'database=%s\nrecords=%s\noperations=%s\nload_threads=%s\nrun_threads=%s\n' \
    "${database}" "${records}" "${operations}" "${load_threads}" "${run_threads}"
  printf 'lifecycle=same-process-load-immediately-followed-by-run\n'
  printf 'load_seconds=%s\nload_throughput_ops_s=%s\n' \
    "${load_seconds:-missing}" "${load_throughput:-missing}"
  printf 'run_seconds=%s\nrun_throughput_ops_s=%s\ncleanup_seconds=%s\nsettled_throughput_ops_s=%s\n' \
    "${run_seconds:-missing}" "${run_throughput:-missing}" \
    "${cleanup_seconds:-missing}" "${settled_throughput}"
  printf 'max_rss_kib=%s\ndb_kib=%s\n' "${max_rss_kib:-missing}" "${db_kib:-missing}"
  printf 'all_phases_%s\nrun_%s\n' "${disk_all}" "${disk_run}"
  printf 'log=%s\ntime_log=%s\niostat=%s\nresources=%s\n' \
    "${log}" "${time_log}" "${iostat_log}" "${resource_log}"
} > "${status}"

printf '[rocks-load-run-result] state=%s load_ops_s=%s run_ops_s=%s settled_ops_s=%s rss_kib=%s db_kib=%s run_%s\n' \
  "${gate}" "${load_throughput:-missing}" "${run_throughput:-missing}" \
  "${settled_throughput}" "${max_rss_kib:-missing}" "${db_kib:-missing}" \
  "${disk_run}"
[[ ${gate} == COMPLETE ]]
