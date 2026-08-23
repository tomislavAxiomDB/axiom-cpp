#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
records=${YCSB_MATRIX_RECORDS:-400000000}
operations=${YCSB_MATRIX_OPERATIONS:-400000000}
threads=${YCSB_MATRIX_THREADS:-16}
run_version=${YCSB_MATRIX_RUN_VERSION:-$(date -u +%Y%m%dT%H%M%SZ)}
result_dir=${YCSB_MATRIX_RESULT_DIR:-${repo_root}/bench/results/ycsb-400m-abcdf-${run_version}}
axiom_prefix=/mnt/nvme1/axiom-runs/ycsb-400m-${run_version}
rocks_prefix=/mnt/nvme1/rocks-runs/ycsb-400m-${run_version}
base_workload=${YCSB_MATRIX_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-500m-96b}
record_shape=${YCSB_MATRIX_RECORD_SHAPE:-24-byte-zero-padded-key+72-byte-value}
expected_entry_bytes=${YCSB_MATRIX_EXPECTED_ENTRY_BYTES:-96}
rocks_block_size=${YCSB_MATRIX_ROCKS_BLOCK_SIZE:-8192}
axiom_only=${YCSB_MATRIX_AXIOM_ONLY:-0}
axiom_debug_misses=${YCSB_AXIOM_DEBUG_MISSES:-0}
stop_after=${YCSB_MATRIX_STOP_AFTER:-}
matrix_status=${result_dir}/matrix.status
resume_from=${YCSB_MATRIX_RESUME_FROM:-AXIOM-A}

arm_number() {
  case "$1-$2" in
    AXIOM-A) printf 1 ;; AXIOM-B) printf 2 ;; AXIOM-C) printf 3 ;;
    AXIOM-D) printf 4 ;; AXIOM-F) printf 5 ;; ROCKS-A) printf 6 ;;
    ROCKS-B) printf 7 ;; ROCKS-C) printf 8 ;; ROCKS-D) printf 9 ;;
    ROCKS-F) printf 10 ;;
    *) return 1 ;;
  esac
}

resume_engine=${resume_from%-*}
resume_workload=${resume_from#*-}
if ! resume_arm=$(arm_number "${resume_engine}" "${resume_workload}"); then
  printf 'invalid YCSB_MATRIX_RESUME_FROM=%s\n' "${resume_from}" >&2
  exit 2
fi

mkdir -p "${result_dir}"
if [[ ${resume_arm} -eq 1 && -e ${matrix_status} ]]; then
  printf 'REFUSED: status already exists: %s\n' "${matrix_status}" >&2
  exit 2
fi
if [[ ${resume_arm} -gt 1 && ! -e ${matrix_status} ]]; then
  printf 'REFUSED: resume status does not exist: %s\n' "${matrix_status}" >&2
  exit 2
fi

arm=0
preflight_engines='AXIOM ROCKS'
if [[ ${axiom_only} != 0 ]]; then preflight_engines='AXIOM'; fi
for engine in ${preflight_engines}; do
  for workload in A B C D F; do
    arm=$((arm + 1))
    (( arm < resume_arm )) && continue
    if [[ ${engine} == AXIOM ]]; then
      target=${axiom_prefix}-${workload}
    else
      target=${rocks_prefix}-${workload}
    fi
    if [[ -e ${target} ]]; then
      printf 'state=REFUSED\nexisting_path=%s\n' "${target}" > "${matrix_status}"
      exit 2
    fi
  done
done

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
repo_diff_sha256=$(git -C "${repo_root}" diff --binary | sha256sum | awk '{print $1}')
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)

write_matrix_status() {
  local state=$1 engine=$2 workload=$3 arm=$4
  {
    printf 'state=%s\nengine=%s\nworkload=%s\narm=%s\n' \
      "${state}" "${engine}" "${workload}" "${arm}"
    printf 'updated_utc=%s\nrecords=%s\noperations=%s\nthreads=%s\n' \
      "$(date -u +%FT%TZ)" "${records}" "${operations}" "${threads}"
    printf 'record_shape=%s\n' "${record_shape}"
    printf 'rocks_block_size=%s\n' "${rocks_block_size}"
    printf 'repo_commit=%s\nrepo_diff_sha256=%s\nycsb_commit=%s\n' \
      "${repo_commit}" "${repo_diff_sha256}" "${ycsb_commit}"
    printf 'result_dir=%s\n' "${result_dir}"
  } > "${matrix_status}"
}

monitor_process() {
  local pid=$1 target=$2 engine=$3 workload=$4 output=$5
  local tick=0
  while kill -0 "${pid}" 2>/dev/null; do
    local rss anon file vms readb writeb dbk avail memavail cached dirty writeback
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
    avail=$(df -B1 --output=avail /mnt/nvme1 | tail -n 1 | tr -d ' ')
    memavail=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo)
    cached=$(awk '/^Cached:/ {print $2}' /proc/meminfo)
    dirty=$(awk '/^Dirty:/ {print $2}' /proc/meminfo)
    writeback=$(awk '/^Writeback:/ {print $2}' /proc/meminfo)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$(date -u +%FT%TZ)" "${engine}" "${workload}" "${pid}" \
      "${rss:-0}" "${anon:-0}" "${file:-0}" "${vms:-0}" "${dbk:-0}" \
      "${readb:-0}" "${writeb:-0}" "${avail:-0}" "${memavail:-0}" \
      "${cached:-0}" "${dirty:-0}:${writeback:-0}" >> "${output}"
    tick=$((tick + 1))
    if (( tick % 6 == 0 )); then
      printf '[matrix-progress] engine=%s workload=%s elapsed=%ss rss_kib=%s db_kib=%s\n' \
        "${engine}" "${workload}" "$((tick * 5))" "${rss:-0}" "${dbk:-0}"
    fi
    sleep 5
  done
}

run_one() {
  local engine=$1 workload=$2 arm=$3 target=$4
  shift 4
  local log=${result_dir}/${engine}-${workload}.log
  local time_log=${result_dir}/${engine}-${workload}.time
  local resource=${result_dir}/${engine}-${workload}-resources.tsv
  local iostat_log=${result_dir}/${engine}-${workload}-iostat.log
  local status=${result_dir}/${engine}-${workload}.status
  local disk_summary=${result_dir}/${engine}-${workload}-disk-util.txt

  local avail_bytes
  avail_bytes=$(df -B1 --output=avail /mnt/nvme1 | tail -n 1 | tr -d ' ')
  if (( avail_bytes < 85899345920 )); then
    printf 'state=FAILED\nreason=less_than_80GiB_available\navailable_bytes=%s\n' \
      "${avail_bytes}" > "${status}"
    write_matrix_status FAILED "${engine}" "${workload}" "${arm}"
    return 1
  fi

  write_matrix_status RUNNING "${engine}" "${workload}" "${arm}"
  printf 'utc\tengine\tworkload\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tdb_kib\tread_bytes\twrite_bytes\tfs_avail_bytes\tmem_available_kib\tcached_kib\tdirty_kib:writeback_kib\n' > "${resource}"
  {
    printf 'state=RUNNING\nengine=%s\nworkload=%s\narm=%s\n' \
      "${engine}" "${workload}" "${arm}"
    printf 'started_utc=%s\ntarget=%s\nrecords=%s\noperations=%s\nthreads=%s\n' \
      "$(date -u +%FT%TZ)" "${target}" "${records}" "${operations}" "${threads}"
  } > "${status}"
  {
    printf 'engine=%s workload=%s arm=%s started_utc=%s\n' \
      "${engine}" "${workload}" "${arm}" "$(date -u +%FT%TZ)"
    printf 'target=%s\nrecords=%s operations=%s threads=%s\n' \
      "${target}" "${records}" "${operations}" "${threads}"
    printf 'record_shape=%s\n' "${record_shape}"
    printf 'rocks_block_size=%s\n' "${rocks_block_size}"
    printf 'repo_commit=%s repo_diff_sha256=%s ycsb_commit=%s\n' \
      "${repo_commit}" "${repo_diff_sha256}" "${ycsb_commit}"
    printf 'axiom_binary_sha256=%s\nrocks_binary_sha256=%s\ncommand=' \
      "$(sha256sum "${ycsb_root}/build-axiom/ycsb" | awk '{print $1}')" \
      "$(sha256sum "${ycsb_root}/build-rocks/ycsb" | awk '{print $1}')"
    printf '%q ' "$@"
    printf '\n'
  } > "${log}"

  iostat -y -x -d -m 1 > "${iostat_log}" 2>&1 &
  local iostat_pid=$!
  /usr/bin/time -v -o "${time_log}" "$@" >> "${log}" 2>&1 &
  local timer_pid=$!
  local pid=
  for _ in $(seq 1 1000); do
    pid=$(pgrep -P "${timer_pid}" | head -1)
    [[ -n ${pid} ]] && break
    kill -0 "${timer_pid}" 2>/dev/null || break
    sleep 0.01
  done
  if [[ -z ${pid} ]]; then
    wait "${timer_pid}"
    local early_rc=$?
    kill "${iostat_pid}" 2>/dev/null || true
    wait "${iostat_pid}" 2>/dev/null || true
    printf 'benchmark child unavailable; timer_exit=%s\n' "${early_rc}" >> "${log}"
    write_matrix_status FAILED "${engine}" "${workload}" "${arm}"
    return 1
  fi

  monitor_process "${pid}" "${target}" "${engine}" "${workload}" "${resource}"
  wait "${timer_pid}"
  local rc=$?
  kill "${iostat_pid}" 2>/dev/null || true
  wait "${iostat_pid}" 2>/dev/null || true

  local db_kib db_human disk_line run_disk_line load_s run_s cleanup_s run_settled rss_kib
  db_kib=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
  db_human=$(du -sh "${target}" 2>/dev/null | awk '{print $1}')
  disk_line=$(awk '$1=="nvme1n1" {n++; s+=$NF; if($NF>m)m=$NF} END {if(n) printf "samples=%d avg_util_pct=%.2f peak_util_pct=%.2f",n,s/n,m}' "${iostat_log}")
  printf '%s\n' "${disk_line}" > "${disk_summary}"
  load_s=$(awk '/^Load runtime\(sec\):/{print $3}' "${log}" | tail -1)
  run_s=$(awk '/^Run runtime\(sec\):/{print $3}' "${log}" | tail -1)
  cleanup_s=$(awk '/^Run cleanup\(sec\):/{print $3}' "${log}" | tail -1)
  run_settled=missing
  if [[ -n ${run_s} && -n ${cleanup_s} ]]; then
    run_settled=$(awk -v n="${operations}" -v run="${run_s}" -v clean="${cleanup_s}" \
      'BEGIN {printf "%.2f", n/(run+clean)}')
  fi
  # The load and workload run in one process. iostat begins immediately before
  # that process and emits one device row per second, so use the measured load
  # duration to isolate the foreground RUN interval. Two samples at each edge
  # are excluded to keep phase transitions out of the average.
  run_disk_line=$(awk -v loadsec="${load_s:-0}" -v runsec="${run_s:-0}" '
    $1=="nvme1n1" {
      sample++
      first=int(loadsec)+3
      last=int(loadsec+runsec)-2
      if (sample >= first && sample <= last) {
        n++; riops+=$2; rmib+=$3; rawait+=$6
        wiops+=$8; wmib+=$9; wawait+=$12
        queue+=$(NF-1); util+=$NF
        if ($NF>peak) peak=$NF
      }
    }
    END {if(n) printf "run_samples=%d run_read_iops=%.2f run_read_mib_s=%.2f run_read_await_ms=%.3f run_write_iops=%.2f run_write_mib_s=%.2f run_write_await_ms=%.3f run_avg_queue=%.2f run_util_pct=%.2f run_peak_util_pct=%.2f", n,riops/n,rmib/n,rawait/n,wiops/n,wmib/n,wawait/n,queue/n,util/n,peak}
  ' "${iostat_log}")
  printf '%s\n' "${run_disk_line}" >> "${disk_summary}"
  rss_kib=$(awk -F: '/Maximum resident set size/{gsub(/^[[:space:]]+/,"",$2); print $2}' "${time_log}")

  local gate=COMPLETE reason=none
  if [[ ${rc} -ne 0 ]]; then gate=FAILED; reason="benchmark_exit_${rc}"; fi
  if ! grep -Fqx "Load operations(ops): ${records}" "${log}"; then gate=FAILED; reason=load_count; fi
  if ! grep -Fqx "Run operations(ops): ${operations}" "${log}"; then gate=FAILED; reason=run_count; fi
  if [[ ${engine} == AXIOM ]] && ! grep -Fq 'K_FIELD_DRIFT_LEVELS=0' "${log}"; then
    gate=FAILED; reason=k_field_drift
  fi
  # A fatal exit necessarily omits end-of-run drift telemetry. Keep the direct
  # failure as the final reason instead of overwriting it with the secondary
  # missing-telemetry symptom.
  if grep -Eq 'FATAL|READ-FAILED|INSERT-FAILED|UPDATE-FAILED|status=incomplete' "${log}"; then
    gate=FAILED; reason=fatal_or_operation_failure
  fi
  {
    printf 'state=%s\nreason=%s\nexit=%s\nengine=%s\nworkload=%s\narm=%s\n' \
      "${gate}" "${reason}" "${rc}" "${engine}" "${workload}" "${arm}"
    printf 'finished_utc=%s\nload_seconds=%s\nrun_seconds=%s\ncleanup_seconds=%s\n' \
      "$(date -u +%FT%TZ)" "${load_s:-missing}" "${run_s:-missing}" "${cleanup_s:-missing}"
    printf 'run_settled_throughput_ops_s=%s\nmax_rss_kib=%s\ndb_kib=%s\ndb_human=%s\n' \
      "${run_settled}" "${rss_kib:-missing}" "${db_kib:-missing}" "${db_human:-missing}"
    printf '%s\n' "${disk_line}"
    printf '%s\n' "${run_disk_line}"
    printf 'log=%s\ntime_log=%s\nresources=%s\niostat=%s\n' \
      "${log}" "${time_log}" "${resource}" "${iostat_log}"
  } > "${status}"
  printf '[matrix-result] engine=%s workload=%s state=%s load_s=%s run_s=%s cleanup_s=%s settled_ops_s=%s rss_kib=%s db=%s %s\n' \
    "${engine}" "${workload}" "${gate}" "${load_s:-missing}" "${run_s:-missing}" \
    "${cleanup_s:-missing}" "${run_settled}" "${rss_kib:-missing}" "${db_human:-missing}" "${run_disk_line}"

  if [[ ${gate} != COMPLETE ]]; then
    write_matrix_status FAILED "${engine}" "${workload}" "${arm}"
    return 1
  fi

  # Targets are unique, freshly created benchmark payloads under the run's
  # exact prefix. Preserve all result/telemetry files but reclaim each payload
  # before the next arm so compaction headroom cannot exhaust the NVMe.
  case "${target}" in
    "${axiom_prefix}"-[ABCDF]|"${rocks_prefix}"-[ABCDF]) find "${target}" -depth -delete ;;
    *)
      printf 'refusing to reclaim unexpected target: %s\n' "${target}" >> "${log}"
      write_matrix_status FAILED "${engine}" "${workload}" "${arm}"
      return 1
      ;;
  esac
  printf 'payload_reclaimed_utc=%s target=%s\n' "$(date -u +%FT%TZ)" "${target}" >> "${log}"
}

run_engine() {
  local engine=$1 arm_base=$2
  local binary dbname prefix
  if [[ ${engine} == AXIOM ]]; then
    binary=${ycsb_root}/build-axiom/ycsb
    dbname=axiom
    prefix=${axiom_prefix}
  else
    binary=${ycsb_root}/build-rocks/ycsb
    dbname=rocksdb
    prefix=${rocks_prefix}
  fi
  local workload read update rmw insert dist arm target
  while read -r workload read update rmw insert dist; do
    arm=$((arm_base++))
    (( arm < resume_arm )) && continue
    target=${prefix}-${workload}
    local -a common=("${binary}" -db "${dbname}" -threads "${threads}"
      -P "${base_workload}" -p recordcount="${records}"
      -p operationcount="${operations}" -p readproportion="${read}"
      -p updateproportion="${update}" -p readmodifywriteproportion="${rmw}"
      -p insertproportion="${insert}" -p scanproportion=0
      -p requestdistribution="${dist}" -p measurementtype=hdrhistogram
      -s -load -run)
    local run_rc=0
    if [[ ${engine} == AXIOM ]]; then
      run_one "${engine}" "${workload}" "${arm}" "${target}" \
        env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
        AXIOM_PACE_COMPENSATE=1 AXIOM_WAL_FSYNC_MS=5 \
        AXIOM_TRLMAP_PARALLEL_REMOVE=1 "${common[@]}" \
        -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
        -p axiom.wal_max_bytes=65536 -p axiom.wal_max_entries=1000 \
        -p axiom.size_tiered=true -p axiom.fused_l0_promotion=false \
        -p axiom.coalesced_l0_flush=false -p axiom.memtable_shards=32 \
        -p axiom.adaptive_memtable_shards=true \
        -p axiom.memtable_bytes=11960320 \
        -p axiom.memtable_pipeline_budget_bytes=637534208 \
        -p axiom.memtable_expected_entry_bytes="${expected_entry_bytes}" \
        -p axiom.max_immutable_memtable_sets=4 \
        -p axiom.delayed_write_bytes_per_sec=0 \
        -p axiom.flush_backlog_slowdown_sets=2 \
        -p axiom.flush_backlog_stop_sets=4 -p axiom.adaptive_memtable_bytes=0 \
        -p axiom.flush_threads=8 -p axiom.flush_sort_threads=0 \
        -p axiom.compaction_threads=4 -p axiom.merge_partitions=2 \
        -p axiom.k_l0=8 -p axiom.k_general=8 \
        -p axiom.malloc_trim_interval_ms=1000 \
        -p axiom.trlmap_governor_fill=0.785 \
        -p axiom.trlmap_governor_fpr=0.05 \
        -p axiom.trlmap_governor_poll_ms=100 -p axiom.routing_sample_ms=250 \
        -p axiom.routing_samples_path="${result_dir}/AXIOM-${workload}-routing-samples.tsv" \
        -p axiom.debug_misses="${axiom_debug_misses}" || run_rc=$?
    else
      run_one "${engine}" "${workload}" "${arm}" "${target}" \
        "${common[@]}" -p rocksdb.dbname="${target}" \
        -p rocksdb.destroy=false -p rocksdb.preset=meta_direct_nocache \
        -p rocksdb.block_size="${rocks_block_size}" \
        -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true || run_rc=$?
    fi
    (( run_rc == 0 )) || return "${run_rc}"
    if [[ -n ${stop_after} && ${engine}-${workload} == "${stop_after}" ]]; then
      printf '[matrix-stop-after] arm=%s result_dir=%s\n' \
        "${stop_after}" "${result_dir}"
      return 0
    fi
  done <<'EOF'
A 0.50 0.50 0.00 0.00 zipfian
B 0.95 0.05 0.00 0.00 zipfian
C 1.00 0.00 0.00 0.00 zipfian
D 0.95 0.00 0.00 0.05 latest
F 0.50 0.00 0.50 0.00 zipfian
EOF
}

if (( resume_arm <= 5 )); then
  write_matrix_status RUNNING AXIOM "${resume_workload}" "${resume_arm}"
  run_engine AXIOM 1 || exit $?
fi
if [[ ${axiom_only} != 0 ]]; then
  write_matrix_status COMPLETE ALL ALL 5
  printf '[matrix-complete] engine=AXIOM result_dir=%s\n' "${result_dir}"
  exit 0
fi
write_matrix_status RUNNING ROCKS A 6
run_engine ROCKS 6 || exit $?
write_matrix_status COMPLETE ALL ALL 10
printf '[matrix-complete] result_dir=%s\n' "${result_dir}"
