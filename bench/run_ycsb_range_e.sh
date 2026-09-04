#!/usr/bin/env bash
# Tracked Workload E (or load-only) run for the Axiom YCSB adapter.
#
# One transient `systemd --user` service owns the whole measurement: fio
# calibration before and after, one-second iostat, /usr/bin/time -v, the fast
# RSS sampler, and the ycsb process itself. KillMode=control-group means a stop
# through bench/stop_tracked_ycsb_run.sh takes every child with it.
#
# Every property name below is one the adapter actually reads (see
# third_party/YCSB-cpp/axiom/axiom_db.cc). The discarded range-scan runs passed
# axiom.max_immutable, axiom.lsm_k_l0, axiom.lsm_k_general,
# axiom.flush_slowdown_sets, axiom.flush_stop_sets and axiom.trl_governor_*;
# none of those names exist, so those runs silently used adapter defaults for
# them. Do not copy command lines from old logs without checking the names.
#
# Usage (all through the environment):
#   RANGE_E_TAG=baseline-load RANGE_E_PHASES=load bench/run_ycsb_range_e.sh
#   RANGE_E_TAG=e-phase2 RANGE_E_PHASES="load run" bench/run_ycsb_range_e.sh
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

tag=${RANGE_E_TAG:-range-e}
records=${RANGE_E_RECORDS:-100000000}
operations=${RANGE_E_OPS:-10000000}
threads=${RANGE_E_THREADS:-96}
phases=${RANGE_E_PHASES:-"load run"}
scan_proportion=${RANGE_E_SCAN_PROPORTION:-0.95}
insert_proportion=${RANGE_E_INSERT_PROPORTION:-0.05}
min_scan=${RANGE_E_MIN_SCAN:-1}
max_scan=${RANGE_E_MAX_SCAN:-100}
db_root=${RANGE_E_DB_ROOT:-/mnt/nvme1}
engine=${RANGE_E_ENGINE:-axiom}   # axiom | rocks
case ${engine} in axiom|rocks) ;; *) printf 'invalid engine: %s\n' "${engine}" >&2; exit 2 ;; esac
if [[ ${engine} == rocks ]]; then
  ycsb=${RANGE_E_YCSB:-${repo_root}/third_party/YCSB-cpp/build-rocks/ycsb}
else
  ycsb=${RANGE_E_YCSB:-${repo_root}/third_party/YCSB-cpp/build-axiom/ycsb}
fi
# RocksDB gets the matrix script's best-known load treatment (16 load threads,
# 4 KiB aligned blocks, 16 background jobs, 4 subcompactions); run threads match.
rocks_load_threads=${RANGE_E_ROCKS_LOAD_THREADS:-16}
workload=${RANGE_E_WORKLOAD:-${repo_root}/third_party/YCSB-cpp/workloads/axiom-turtlekv-128b}
fiocal_dev_file=${RANGE_E_FIOCAL_DEV_FILE:-/mnt/nvme1/fio_frontier_test}
fiocal_duration=${RANGE_E_FIOCAL_DURATION:-30}
extra_props=${RANGE_E_EXTRA_PROPS:-}
extra_env=${RANGE_E_EXTRA_ENV:-}
foreground=${RANGE_E_FOREGROUND:-false}
result_dir=${RANGE_E_RESULT_DIR:-}
unit=${RANGE_E_UNIT:-}

for v in records operations threads min_scan max_scan fiocal_duration; do
  case ${!v} in
    ''|*[!0-9]*) printf 'invalid %s: %s\n' "$v" "${!v}" >&2; exit 2 ;;
  esac
done
case ${tag} in
  *[!A-Za-z0-9._-]*|'') printf 'invalid tag: %s\n' "${tag}" >&2; exit 2 ;;
esac
[[ -x ${ycsb} ]] || { printf 'ycsb binary missing: %s\n' "${ycsb}" >&2; exit 2; }
[[ -f ${workload} ]] || { printf 'workload missing: %s\n' "${workload}" >&2; exit 2; }
[[ -d ${db_root} ]] || { printf 'db root missing: %s\n' "${db_root}" >&2; exit 2; }

load_flag=""; run_flag=""
for phase in ${phases}; do
  case ${phase} in
    load) load_flag=-load ;;
    run) run_flag=-run ;;
    *) printf 'unknown phase: %s\n' "${phase}" >&2; exit 2 ;;
  esac
done
[[ -n ${load_flag}${run_flag} ]] || { printf 'no phases requested\n' >&2; exit 2; }

now_utc() { date -u +%Y-%m-%dT%H:%M:%SZ; }

if [[ ${foreground} != true ]]; then
  # Serial only: two device-heavy runs invalidate both.
  if pgrep -x ycsb >/dev/null || pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null; then
    printf 'refusing to launch: a ycsb/axiom-cpp/fio process is already running\n' >&2
    pgrep -a -x ycsb; pgrep -a -x axiom-cpp; pgrep -a -x fio
    exit 3
  fi
  systemctl --user is-system-running --quiet 2>/dev/null || \
    [[ $(systemctl --user is-system-running 2>/dev/null) == degraded ]] || {
    printf 'systemd --user is not available; set RANGE_E_FOREGROUND=true to run inline\n' >&2
    exit 2
  }
  stamp=$(date -u +%Y%m%dT%H%M%SZ)
  suffix=$(head -c 6 /dev/urandom | base64 | tr -dc 'A-Za-z0-9' | head -c 6)
  result_dir=${db_root}/axiom-${tag}.${stamp}.${suffix}
  unit=axiom-ycsb-range-e-${tag}-${stamp}
  mkdir -p "${result_dir}"
  {
    printf 'state=SUBMITTING\nunit=%s.service\nresult_dir=%s\nsubmitted_utc=%s\n' \
      "${unit}" "${result_dir}" "$(now_utc)"
  } > "${result_dir}/tracked-service.status"
  {
    printf 'tag=%s\nengine=%s\nrecords=%s\noperations=%s\nthreads=%s\nphases=%s\n' \
      "${tag}" "${engine}" "${records}" "${operations}" "${threads}" "${phases}"
    printf 'scan_proportion=%s\ninsert_proportion=%s\nmin_scan=%s\nmax_scan=%s\n' \
      "${scan_proportion}" "${insert_proportion}" "${min_scan}" "${max_scan}"
    printf 'ycsb=%s\nycsb_sha256=%s\n' "${ycsb}" "$(sha256sum "${ycsb}" | awk '{print $1}')"
    printf 'repo_commit=%s\nrepo_dirty_sha256=%s\n' \
      "$(git -C "${repo_root}" rev-parse HEAD 2>/dev/null || echo unknown)" \
      "$(git -C "${repo_root}" diff 2>/dev/null | sha256sum | awk '{print $1}')"
    printf 'extra_props=%s\nextra_env=%s\nfiocal_dev_file=%s\n' \
      "${extra_props}" "${extra_env}" "${fiocal_dev_file}"
  } > "${result_dir}/launch.env"
  # Descriptor limit: a 1B-record Axiom database has ~2,350 SST files and
  # RocksDB about half that; the default soft limit of 1,024 produced EMFILE
  # on every scan and on the WAL sync worker at 1B (2026-09-04). Raise it for
  # the unit; the value is clamped to the user manager's hard limit.
  systemd-run --user --quiet --collect --unit="${unit}" \
    --property=Type=exec --property=KillMode=control-group \
    --property=TimeoutStopSec=30s \
    --property=LimitNOFILE="${RANGE_E_NOFILE:-1048576}" \
    --setenv=RANGE_E_FOREGROUND=true \
    --setenv=RANGE_E_RESULT_DIR="${result_dir}" \
    --setenv=RANGE_E_UNIT="${unit}.service" \
    --setenv=RANGE_E_TAG="${tag}" --setenv=RANGE_E_RECORDS="${records}" \
    --setenv=RANGE_E_OPS="${operations}" --setenv=RANGE_E_THREADS="${threads}" \
    --setenv=RANGE_E_PHASES="${phases}" \
    --setenv=RANGE_E_SCAN_PROPORTION="${scan_proportion}" \
    --setenv=RANGE_E_INSERT_PROPORTION="${insert_proportion}" \
    --setenv=RANGE_E_MIN_SCAN="${min_scan}" --setenv=RANGE_E_MAX_SCAN="${max_scan}" \
    --setenv=RANGE_E_DB_ROOT="${db_root}" --setenv=RANGE_E_YCSB="${ycsb}" \
    --setenv=RANGE_E_ENGINE="${engine}" \
    --setenv=RANGE_E_ROCKS_LOAD_THREADS="${rocks_load_threads}" \
    --setenv=RANGE_E_WORKLOAD="${workload}" \
    --setenv=RANGE_E_FIOCAL_DEV_FILE="${fiocal_dev_file}" \
    --setenv=RANGE_E_FIOCAL_DURATION="${fiocal_duration}" \
    --setenv=RANGE_E_EXTRA_PROPS="${extra_props}" \
    --setenv=RANGE_E_EXTRA_ENV="${extra_env}" \
    "${BASH_SOURCE[0]}"
  printf '[range-e-tracked] unit=%s.service result_dir=%s status=%s/tracked-service.status\n' \
    "${unit}" "${result_dir}" "${result_dir}"
  exit 0
fi

# ---- inside the service (or RANGE_E_FOREGROUND=true by hand) ----
[[ -n ${result_dir} ]] || { result_dir=${db_root}/axiom-${tag}.$(date -u +%Y%m%dT%H%M%SZ); mkdir -p "${result_dir}"; }
status=${result_dir}/tracked-service.status
db=${result_dir}/db
log=${result_dir}/run.log
started_utc=$(now_utc)
{
  printf 'state=RUNNING\nunit=%s\nstarted_utc=%s\nresult_dir=%s\nservice_pid=%s\n' \
    "${unit:-foreground}" "${started_utc}" "${result_dir}" "$$"
  printf 'records=%s\noperations=%s\nthreads=%s\nphases=%s\n' \
    "${records}" "${operations}" "${threads}" "${phases}"
} > "${status}"

run_fiocal() {
  local label=$1 out=$2
  [[ -n ${fiocal_dev_file} && -f ${fiocal_dev_file} ]] || { printf 'fiocal disabled\n' > "${out}"; return 0; }
  env DEV_FILE="${fiocal_dev_file}" DUR="${fiocal_duration}" DURC="${fiocal_duration}" \
    "${repo_root}/bench/fiocal.sh" "${label}" > "${out}" 2>&1 || true
}

run_fiocal "${tag}-pre" "${result_dir}/fiocal-pre.log"

iostat -y -x -d -m 1 > "${result_dir}/iostat.log" 2>&1 &
iostat_pid=$!

db_binding=axiom; load_threads=${threads}
if [[ ${engine} == rocks ]]; then db_binding=rocksdb; load_threads=${rocks_load_threads}; fi
common=(
  "${ycsb}" -db "${db_binding}" -threads "${threads}" -P "${workload}"
  -p loadthreadcount="${load_threads}" -p runthreadcount="${threads}"
  -p recordcount="${records}" -p operationcount="${operations}"
  -p readproportion=0 -p updateproportion=0 -p readmodifywriteproportion=0
  -p scanproportion="${scan_proportion}" -p insertproportion="${insert_proportion}"
  -p requestdistribution=zipfian
  -p minscanlength="${min_scan}" -p maxscanlength="${max_scan}"
  -p scanlengthdistribution=uniform
  -p measurementtype=hdrhistogram -s
)
axiom_props=(
  -p axiom.dbpath="${db}" -p axiom.disable_wal=false
  -p axiom.wal_max_bytes=65536 -p axiom.wal_max_entries=1000
  -p axiom.size_tiered=true -p axiom.fused_l0_promotion=false
  -p axiom.coalesced_l0_flush=false
  -p axiom.memtable_shards=32 -p axiom.adaptive_memtable_shards=true
  -p axiom.memtable_bytes=11960320
  -p axiom.memtable_pipeline_budget_bytes=637534208
  -p axiom.resident_pipeline_budget_bytes=0
  -p axiom.memtable_expected_entry_bytes=128
  -p axiom.max_immutable_memtable_sets=4
  -p axiom.l0_max_generations=4 -p axiom.l0_full_speed_generations=2
  -p axiom.delayed_write_bytes_per_sec=33554432
  -p axiom.flush_backlog_slowdown_sets=2 -p axiom.flush_backlog_stop_sets=4
  -p axiom.adaptive_memtable_bytes=0
  -p axiom.flush_threads=8 -p axiom.flush_sort_threads=0
  -p axiom.compaction_threads=4 -p axiom.merge_partitions=2
  -p axiom.k_l0=8 -p axiom.k_general=8
  -p axiom.malloc_trim_interval_ms=1000
  -p axiom.trlmap_governor_fill=0.785 -p axiom.trlmap_governor_fpr=0.05
  -p axiom.trlmap_governor_poll_ms=100
  -p axiom.routing_sample_ms=250
  -p axiom.routing_samples_path="${result_dir}/routing-samples.tsv"
  -p axiom.memory_sample_ms=250
  -p axiom.memory_samples_path="${result_dir}/memory-samples.tsv"
  -p axiom.debug_misses=0 -p axiom.align_small_records=true
)
# shellcheck disable=SC2206
extra=(${extra_props})
# shellcheck disable=SC2206
extra_environment=(${extra_env})
rocks_props=(
  -p rocksdb.dbname="${db}" -p rocksdb.destroy=false
  -p rocksdb.preset=meta_direct_nocache
  -p rocksdb.block_size=4096 -p rocksdb.block_align=true
  -p rocksdb.max_background_jobs=16 -p rocksdb.max_subcompactions=4
  -p rocksdb.enable_pipelined_write=true -p rocksdb.max_open_files=-1
  -p rocksdb.write_thread_max_yield_usec=500 -p rocksdb.write_thread_slow_yield_usec=3
  -p rocksdb.wal_bytes_per_sync=0
  -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true
)
if [[ ${engine} == rocks ]]; then
  command=(
    env "${extra_environment[@]}"
    "${common[@]}" "${rocks_props[@]}" "${extra[@]}" ${load_flag} ${run_flag}
  )
else
  # MALLOC_ARENA_MAX=16, not the matrix script's 2. MEASURED on one binary,
  # 10M Workload E, 96 threads: 2 arenas 27,896 tx/s (482 s kernel time on
  # arena locks), 16 arenas 73,915 tx/s. YCSB's own per-record result
  # vectors and strings are the remaining allocation traffic and every engine
  # pays them. At 100M the 16-arena run's peak RSS (833 MB) was below the
  # 2-arena load baseline (876 MB). Override with RANGE_E_EXTRA_ENV.
  command=(
    env MALLOC_ARENA_MAX=16 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_PACE_COMPENSATE=1
    AXIOM_WAL_FSYNC_MS=5 AXIOM_TRLMAP_PARALLEL_REMOVE=1 "${extra_environment[@]}"
    "${common[@]}" "${axiom_props[@]}" "${extra[@]}" ${load_flag} ${run_flag}
  )
fi
printf '%q ' "${command[@]}" > "${result_dir}/command.txt"; echo >> "${result_dir}/command.txt"

/usr/bin/time -v -o "${result_dir}/time.log" "${command[@]}" > "${log}" 2>&1 &
ycsb_wrapper_pid=$!
sleep 1
ycsb_pid=$(pgrep -P "${ycsb_wrapper_pid}" -x ycsb || pgrep -x ycsb | head -1 || true)
printf 'ycsb_pid=%s\n' "${ycsb_pid:-unknown}" >> "${status}"
rss_pid=""
if [[ -n ${ycsb_pid} ]]; then
  "${repo_root}/bench/sample_process_rss.sh" "${ycsb_pid}" \
    "${result_dir}/fast-rss-samples.tsv" 250 "${result_dir}/fast-rss-peak" \
    > "${result_dir}/rss-sampler.log" 2>&1 &
  rss_pid=$!
fi
set +e
wait "${ycsb_wrapper_pid}"; exit_code=$?
set -e
kill "${iostat_pid}" 2>/dev/null || true; wait "${iostat_pid}" 2>/dev/null || true
[[ -n ${rss_pid} ]] && { kill "${rss_pid}" 2>/dev/null || true; wait "${rss_pid}" 2>/dev/null || true; }

run_fiocal "${tag}-post" "${result_dir}/fiocal-post.log"

# A load-only run has no Run lines; every extraction must tolerate no match
# under pipefail or the EXITED record is never written (that happened once).
extract() { { grep -o "$1" "${log}" || true; } | tail -1 | awk '{print $NF}'; }
load_tp=$(extract 'Load throughput(ops/sec): [0-9.e+]*')
load_rt=$(extract 'Load runtime(sec): [0-9.e+]*')
run_tp=$(extract 'Run throughput(ops/sec): [0-9.e+]*')
run_rt=$(extract 'Run runtime(sec): [0-9.e+]*')
scan_line=$( { grep -o '\[axiom-scan\] phase=foreground.*' "${log}" || true; } | tail -1)
{
  printf 'state=EXITED\nexit=%s\nfinished_utc=%s\n' "${exit_code}" "$(now_utc)"
  printf 'load_seconds=%s\nload_ops_per_sec=%s\nrun_seconds=%s\nrun_ops_per_sec=%s\n' \
    "${load_rt:-}" "${load_tp:-}" "${run_rt:-}" "${run_tp:-}"
  printf 'scan_summary=%s\n' "${scan_line:-}"
} >> "${status}"
exit "${exit_code}"
