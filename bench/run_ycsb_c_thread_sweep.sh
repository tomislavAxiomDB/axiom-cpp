#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
binary=${ycsb_root}/build-axiom/ycsb
base_workload=${YCSB_SWEEP_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-500m-96b}
target=${YCSB_SWEEP_DB:-/mnt/nvme1/axiom-runs/ycsb-400m-capacity-floor-20260821T014657Z-C}
records=${YCSB_SWEEP_RECORDS:-400000000}
operations=${YCSB_SWEEP_OPERATIONS:-20000000}
expected_entry_bytes=${YCSB_SWEEP_EXPECTED_ENTRY_BYTES:-96}
align_small_records=${YCSB_SWEEP_ALIGN_SMALL_RECORDS:-0}
thread_points=${YCSB_SWEEP_THREADS:-32 64 96 128 192 256}
fresh_load=${YCSB_SWEEP_FRESH_LOAD:-0}
run_version=${YCSB_SWEEP_VERSION:-$(date -u +%Y%m%dT%H%M%SZ)}
result_dir=${YCSB_SWEEP_RESULT_DIR:-${repo_root}/bench/results/ycsb-c-thread-sweep-${run_version}}
summary=${result_dir}/summary.tsv
repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
repo_diff_sha256=$(git -C "${repo_root}" diff --binary | sha256sum | awk '{print $1}')
binary_sha256=$(sha256sum "${binary}" | awk '{print $1}')

if [[ ${fresh_load} == 0 && ! -d ${target} ]]; then
  printf 'missing sweep database: %s\n' "${target}" >&2
  exit 2
fi
if [[ ${fresh_load} != 0 && -e ${target} ]]; then
  printf 'refusing existing fresh-load target: %s\n' "${target}" >&2
  exit 2
fi
if [[ -e ${result_dir} ]]; then
  printf 'refusing existing result directory: %s\n' "${result_dir}" >&2
  exit 2
fi
mkdir -p "${result_dir}"
printf 'threads\trun_s\tcleanup_s\tforeground_ops_s\tsettled_ops_s\tmean_us\tp90_us\tp99_us\tp999_us\tmax_rss_kib\tread_iops\tread_mib_s\tread_await_ms\tavg_queue\tdisk_util_pct\n' > "${summary}"

for threads in ${thread_points}; do
  case ${threads} in (*[!0-9]*|'') printf 'invalid thread count: %s\n' "${threads}" >&2; exit 2 ;; esac
  log=${result_dir}/C-t${threads}.log
  time_log=${result_dir}/C-t${threads}.time
  iostat_log=${result_dir}/C-t${threads}-iostat.log
  status=${result_dir}/C-t${threads}.status
  printf '[sweep-start] threads=%s utc=%s\n' "${threads}" "$(date -u +%FT%TZ)"
  phase_args=(-run)
  if [[ ${fresh_load} != 0 ]]; then phase_args=(-load -run); fi
  iostat -y -x -d -m 1 > "${iostat_log}" 2>&1 &
  iostat_pid=$!
  /usr/bin/time -v -o "${time_log}" \
    env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
      AXIOM_PACE_COMPENSATE=1 AXIOM_WAL_FSYNC_MS=5 \
      AXIOM_TRLMAP_PARALLEL_REMOVE=1 \
      "${binary}" -db axiom -threads "${threads}" -P "${base_workload}" \
      -p recordcount="${records}" -p operationcount="${operations}" \
      -p readproportion=1.00 -p updateproportion=0.00 \
      -p readmodifywriteproportion=0.00 -p insertproportion=0.00 \
      -p scanproportion=0 -p requestdistribution=zipfian \
      -p measurementtype=hdrhistogram -s "${phase_args[@]}" \
      -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
      -p axiom.align_small_records="${align_small_records}" \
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
      -p axiom.trlmap_governor_poll_ms=100 \
      -p axiom.routing_sample_ms=250 > "${log}" 2>&1
  rc=$?
  kill "${iostat_pid}" 2>/dev/null || true
  wait "${iostat_pid}" 2>/dev/null || true

  run_s=$(awk '/^Run runtime\(sec\):/{print $3}' "${log}" | tail -1)
  cleanup_s=$(awk '/^Run cleanup\(sec\):/{print $3}' "${log}" | tail -1)
  settled=missing
  foreground=missing
  if [[ -n ${run_s} && -n ${cleanup_s} ]]; then
    foreground=$(awk -v n="${operations}" -v run="${run_s}" \
      'BEGIN {printf "%.2f", n/run}')
    settled=$(awk -v n="${operations}" -v run="${run_s}" -v clean="${cleanup_s}" \
      'BEGIN {printf "%.2f", n/(run+clean)}')
  fi
  final_read=$(grep 'operations; \[READ: Count=' "${log}" | tail -1)
  count=$(sed -n 's/.*\[READ: Count=\([0-9]*\).*/\1/p' <<< "${final_read}")
  mean=$(sed -n 's/.* Avg=\([^ ]*\).*/\1/p' <<< "${final_read}")
  p90=$(sed -n 's/.* 90=\([^ ]*\).*/\1/p' <<< "${final_read}")
  p99=$(sed -n 's/.* 99=\([^ ]*\).*/\1/p' <<< "${final_read}")
  p999=$(sed -n 's/.* 99\.9=\([^ ]*\).*/\1/p' <<< "${final_read}")
  rss=$(awk -F: '/Maximum resident set size/{gsub(/^[[:space:]]+/,"",$2); print $2}' "${time_log}")
  disk=$(awk '
    $1=="nvme1n1" && $2+0>100000 && $7+0==4 && $8+0<1 {
      n++; riops+=$2; rmib+=$3; await+=$6; aqu+=$(NF-1); util+=$NF
    }
    END {if(n) printf "%.2f %.2f %.3f %.2f %.2f",riops/n,rmib/n,await/n,aqu/n,util/n}
  ' "${iostat_log}")
  read -r riops rmib await aqu util <<< "${disk}"
  gate=COMPLETE
  reason=none
  if [[ ${rc} -ne 0 ]]; then gate=FAILED; reason="benchmark_exit_${rc}"; fi
  if [[ ${fresh_load} != 0 ]] && ! grep -Fqx "Load operations(ops): ${records}" "${log}"; then gate=FAILED; reason=load_count; fi
  if ! grep -Fqx "Run operations(ops): ${operations}" "${log}"; then gate=FAILED; reason=run_count; fi
  if grep -Eq 'FATAL|READ-FAILED|status=incomplete' "${log}"; then gate=FAILED; reason=fatal_or_operation_failure; fi
  if ! grep -Fq 'K_FIELD_DRIFT_LEVELS=0' "${log}"; then gate=FAILED; reason=k_field_drift; fi
  {
    printf 'state=%s\nreason=%s\nexit=%s\nthreads=%s\nrecords=%s\noperations=%s\n' \
      "${gate}" "${reason}" "${rc}" "${threads}" "${records}" "${operations}"
    printf 'workload=%s\nexpected_entry_bytes=%s\nalign_small_records=%s\n' \
      "${base_workload}" "${expected_entry_bytes}" "${align_small_records}"
    printf 'repo_commit=%s\nrepo_diff_sha256=%s\nbinary_sha256=%s\n' \
      "${repo_commit}" "${repo_diff_sha256}" "${binary_sha256}"
    printf 'run_seconds=%s\ncleanup_seconds=%s\nforeground_ops_s=%s\nsettled_ops_s=%s\n' \
      "${run_s:-missing}" "${cleanup_s:-missing}" "${foreground}" "${settled}"
    printf 'read_count=%s\nmean_us=%s\np90_us=%s\np99_us=%s\np999_us=%s\n' \
      "${count:-missing}" "${mean:-missing}" "${p90:-missing}" "${p99:-missing}" "${p999:-missing}"
    printf 'max_rss_kib=%s\nread_iops=%s\nread_mib_s=%s\nread_await_ms=%s\navg_queue=%s\ndisk_util_pct=%s\n' \
      "${rss:-missing}" "${riops:-missing}" "${rmib:-missing}" "${await:-missing}" "${aqu:-missing}" "${util:-missing}"
  } > "${status}"
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "${threads}" "${run_s:-missing}" "${cleanup_s:-missing}" "${foreground}" "${settled}" \
    "${mean:-missing}" "${p90:-missing}" "${p99:-missing}" "${p999:-missing}" \
    "${rss:-missing}" "${riops:-missing}" "${rmib:-missing}" "${await:-missing}" \
    "${aqu:-missing}" "${util:-missing}" >> "${summary}"
  printf '[sweep-result] threads=%s state=%s foreground_ops_s=%s settled_ops_s=%s read_iops=%s mean_us=%s p99_us=%s\n' \
    "${threads}" "${gate}" "${foreground}" "${settled}" "${riops:-missing}" "${mean:-missing}" "${p99:-missing}"
  [[ ${gate} == COMPLETE ]] || exit 1
done

printf '[sweep-complete] result_dir=%s\n' "${result_dir}"
