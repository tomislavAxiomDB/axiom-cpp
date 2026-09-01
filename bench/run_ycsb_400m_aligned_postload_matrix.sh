#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
fast_rss_sampler=${repo_root}/bench/sample_process_rss.sh
smaps_reporter=${YCSB_POSTLOAD_SMAPS_REPORTER:-${repo_root}/build/axiom-memory-report}
measurement_guard=${repo_root}/bench/guard_benchmark_measurement.sh

records=${YCSB_POSTLOAD_RECORDS:-400000000}
operations=${YCSB_POSTLOAD_OPERATIONS:-400000000}
run_threads=${YCSB_POSTLOAD_RUN_THREADS:-96}
axiom_run_threads=${YCSB_POSTLOAD_AXIOM_RUN_THREADS:-${run_threads}}
rocks_run_threads=${YCSB_POSTLOAD_ROCKS_RUN_THREADS:-${run_threads}}
axiom_load_threads=${YCSB_POSTLOAD_AXIOM_LOAD_THREADS:-96}
rocks_load_threads=${YCSB_POSTLOAD_ROCKS_LOAD_THREADS:-16}
run_version=${YCSB_POSTLOAD_VERSION:-$(date -u +%Y%m%dT%H%M%SZ)}
result_dir=${YCSB_POSTLOAD_RESULT_DIR:-${repo_root}/bench/results/ycsb-postload-${records}-aligned-${run_version}}
payload_root=${YCSB_POSTLOAD_PAYLOAD_ROOT:-/mnt/nvme1}
device=${YCSB_POSTLOAD_IOSTAT_DEVICE:-nvme1n1}
workload_file=${YCSB_POSTLOAD_WORKLOAD:-${ycsb_root}/workloads/axiom-turtlekv-128b}
start_arm=${YCSB_POSTLOAD_START_ARM:-1}
stop_after=${YCSB_POSTLOAD_STOP_AFTER:-}
plan_spec=${YCSB_POSTLOAD_PLAN:-"AXIOM:B ROCKS:B AXIOM:A ROCKS:A AXIOM:D ROCKS:D AXIOM:F ROCKS:F"}
nofile_limit=${YCSB_POSTLOAD_NOFILE_LIMIT:-262144}
foreground=${YCSB_POSTLOAD_FOREGROUND:-false}
tracked_service=${YCSB_POSTLOAD_TRACKED_SERVICE:-}

case ${foreground} in
  true|false) ;;
  *) printf 'invalid foreground value: %s\n' "${foreground}" >&2; exit 2 ;;
esac

# Benchmarks default to a transient user service so losing the invoking SSH,
# browser, or agent terminal cannot deliver SIGHUP or tear down their cgroup.
# The user manager has a stable unit ID for status/stop operations and retains
# stdout in the journal. Set YCSB_POSTLOAD_FOREGROUND=true only when a caller
# deliberately needs synchronous execution tied to its own process lifetime.
if [[ -z ${tracked_service} && ${foreground} == false ]]; then
  if ! systemctl --user is-system-running >/dev/null 2>&1; then
    printf 'the user service manager is unavailable; refusing an untracked benchmark\n' >&2
    exit 2
  fi
  result_hash=$(printf '%s' "${result_dir}" | sha256sum | awk '{print substr($1,1,16)}')
  tracked_service=${YCSB_POSTLOAD_UNIT:-axiom-ycsb-postload-${records}-${result_hash}}
  case ${tracked_service} in
    ''|*[!A-Za-z0-9_.:@-]*)
      printf 'invalid tracked service name: %s\n' "${tracked_service}" >&2
      exit 2
      ;;
  esac
  if systemctl --user cat "${tracked_service}.service" >/dev/null 2>&1; then
    printf 'tracked service already exists: %s.service\n' "${tracked_service}" >&2
    exit 2
  fi

  mkdir -p "${result_dir}"
  tracked_status=${result_dir}/tracked-service.status
  {
    printf 'state=SUBMITTING\nunit=%s.service\nsubmitted_utc=%s\n' \
      "${tracked_service}" "$(date -u +%FT%TZ)"
    printf 'result_dir=%s\nlauncher_pid=%s\n' "${result_dir}" "$$"
  } > "${tracked_status}"

  forwarded_environment=()
  while IFS= read -r -d '' entry; do
    name=${entry%%=*}
    case ${name} in
      YCSB_POSTLOAD_TRACKED_SERVICE|YCSB_POSTLOAD_VERSION|YCSB_POSTLOAD_RESULT_DIR) ;;
      YCSB_POSTLOAD_*) forwarded_environment+=(--setenv="${entry}") ;;
    esac
  done < <(env -0)

  if ! systemd-run --user --quiet --collect \
      --unit="${tracked_service}" \
      --property=Type=exec \
      --property=Restart=no \
      --property=KillMode=control-group \
      --property=TimeoutStopSec=30s \
      --working-directory="${repo_root}" \
      --setenv="YCSB_POSTLOAD_TRACKED_SERVICE=${tracked_service}" \
      --setenv="YCSB_POSTLOAD_VERSION=${run_version}" \
      --setenv="YCSB_POSTLOAD_RESULT_DIR=${result_dir}" \
      "${forwarded_environment[@]}" \
      /usr/bin/bash "${repo_root}/bench/run_ycsb_400m_aligned_postload_matrix.sh"; then
    {
      printf 'state=SUBMIT_FAILED\nunit=%s.service\nfinished_utc=%s\n' \
        "${tracked_service}" "$(date -u +%FT%TZ)"
      printf 'result_dir=%s\nlauncher_pid=%s\n' "${result_dir}" "$$"
    } > "${tracked_status}"
    exit 1
  fi

  printf '[postload-tracked] unit=%s.service result_dir=%s status=%s\n' \
    "${tracked_service}" "${result_dir}" "${tracked_status}"
  systemctl --user show "${tracked_service}.service" \
    --property=ActiveState --property=SubState --property=MainPID \
    --property=ExecMainStatus --no-pager
  exit 0
fi

if [[ -n ${tracked_service} ]]; then
  tracked_status=${result_dir}/tracked-service.status
  update_tracked_status() {
    local exit_code=$?
    local matrix_state=missing
    if [[ -f ${matrix_status:-} ]]; then
      matrix_state=$(awk -F= '$1=="state" {print $2; exit}' \
        "${matrix_status}" 2>/dev/null || printf missing)
    fi
    {
      printf 'state=EXITED\nunit=%s.service\nfinished_utc=%s\n' \
        "${tracked_service}" "$(date -u +%FT%TZ)"
      printf 'result_dir=%s\nservice_pid=%s\nexit=%s\nmatrix_state=%s\n' \
        "${result_dir}" "$$" "${exit_code}" "${matrix_state:-missing}"
    } > "${tracked_status}"
  }
  trap update_tracked_status EXIT
  {
    printf 'state=RUNNING\nunit=%s.service\nstarted_utc=%s\n' \
      "${tracked_service}" "$(date -u +%FT%TZ)"
    printf 'result_dir=%s\nservice_pid=%s\n' "${result_dir}" "$$"
  } > "${tracked_status}"
fi

read -r -a plan <<< "${plan_spec}"
plan_count=${#plan[@]}

axiom_binary=${YCSB_POSTLOAD_AXIOM_BINARY:-${ycsb_root}/build-axiom/ycsb}
rocks_binary=${YCSB_POSTLOAD_ROCKS_BINARY:-${ycsb_root}/build-rocks/ycsb}

rocks_block_size=${YCSB_POSTLOAD_ROCKS_BLOCK_SIZE:-4096}
rocks_block_align=${YCSB_POSTLOAD_ROCKS_BLOCK_ALIGN:-true}
rocks_background_jobs=${YCSB_POSTLOAD_ROCKS_BACKGROUND_JOBS:-16}
rocks_subcompactions=${YCSB_POSTLOAD_ROCKS_SUBCOMPACTIONS:-4}
rocks_writer_yield_usec=${YCSB_POSTLOAD_ROCKS_WRITER_YIELD_USEC:-500}
rocks_slow_yield_usec=${YCSB_POSTLOAD_ROCKS_SLOW_YIELD_USEC:-3}
rocks_wal_bytes_per_sync=${YCSB_POSTLOAD_ROCKS_WAL_BYTES_PER_SYNC:-0}
axiom_pipeline_budget_bytes=${YCSB_POSTLOAD_AXIOM_PIPELINE_BUDGET_BYTES:-637534208}
axiom_resident_pipeline_budget_bytes=${YCSB_POSTLOAD_AXIOM_RESIDENT_PIPELINE_BUDGET_BYTES:-0}
axiom_l0_max_generations=${YCSB_POSTLOAD_AXIOM_L0_MAX_GENERATIONS:-4}
axiom_l0_full_speed_generations=${YCSB_POSTLOAD_AXIOM_L0_FULL_SPEED_GENERATIONS:-2}
axiom_delayed_write_bps=${YCSB_POSTLOAD_AXIOM_DELAYED_WRITE_BYTES_PER_SEC:-0}
axiom_memory_sample_ms=${YCSB_POSTLOAD_AXIOM_MEMORY_SAMPLE_MS:-0}
axiom_routing_sample_ms=${YCSB_POSTLOAD_AXIOM_ROUTING_SAMPLE_MS:-1000}
fast_rss_sample_ms=${YCSB_POSTLOAD_FAST_RSS_SAMPLE_MS:-250}
fiocal_dev_file=${YCSB_POSTLOAD_FIOCAL_DEV_FILE:-}
fiocal_duration=${YCSB_POSTLOAD_FIOCAL_DURATION:-30}
fiocal_combined_duration=${YCSB_POSTLOAD_FIOCAL_COMBINED_DURATION:-30}
delete_database_after_arm=${YCSB_POSTLOAD_DELETE_DATABASE_AFTER_ARM:-false}
min_available_bytes=${YCSB_POSTLOAD_MIN_AVAILABLE_BYTES:-107374182400}

matrix_status=${result_dir}/matrix.status
summary=${result_dir}/summary.tsv

case ${start_arm} in
  ''|*[!0-9]*) printf 'invalid start arm: %s\n' "${start_arm}" >&2; exit 2 ;;
esac
case ${delete_database_after_arm} in
  true|false) ;;
  *) printf 'invalid delete-after-arm value: %s\n' "${delete_database_after_arm}" >&2; exit 2 ;;
esac
case ${nofile_limit} in
  ''|*[!0-9]*) printf 'invalid open-file limit: %s\n' "${nofile_limit}" >&2; exit 2 ;;
esac
case ${axiom_l0_max_generations} in
  ''|*[!0-9]*) printf 'invalid Axiom L0 generation count: %s\n' "${axiom_l0_max_generations}" >&2; exit 2 ;;
esac
if (( axiom_l0_max_generations < 1 || axiom_l0_max_generations > 61 )); then
  printf 'Axiom L0 generation count must be in [1,61]: %s\n' \
    "${axiom_l0_max_generations}" >&2
  exit 2
fi
case ${axiom_l0_full_speed_generations} in
  ''|*[!0-9]*) printf 'invalid Axiom L0 full-speed generation count: %s\n' "${axiom_l0_full_speed_generations}" >&2; exit 2 ;;
esac
if (( axiom_l0_full_speed_generations > 61 )); then
  printf 'Axiom L0 full-speed generation count must be in [0,61]: %s\n' \
    "${axiom_l0_full_speed_generations}" >&2
  exit 2
fi
case ${axiom_delayed_write_bps} in
  ''|*[!0-9]*) printf 'invalid Axiom delayed write rate: %s\n' "${axiom_delayed_write_bps}" >&2; exit 2 ;;
esac
case ${axiom_resident_pipeline_budget_bytes} in
  ''|*[!0-9]*) printf 'invalid Axiom resident pipeline budget: %s\n' "${axiom_resident_pipeline_budget_bytes}" >&2; exit 2 ;;
esac
if (( axiom_resident_pipeline_budget_bytes != 0 &&
      axiom_resident_pipeline_budget_bytes < axiom_pipeline_budget_bytes )); then
  printf 'Axiom resident pipeline budget is below memtable budget: resident=%s memtable=%s\n' \
    "${axiom_resident_pipeline_budget_bytes}" "${axiom_pipeline_budget_bytes}" >&2
  exit 2
fi
case ${axiom_memory_sample_ms} in
  ''|*[!0-9]*) printf 'invalid Axiom memory sample interval: %s\n' "${axiom_memory_sample_ms}" >&2; exit 2 ;;
esac
case ${axiom_routing_sample_ms} in
  ''|*[!0-9]*) printf 'invalid Axiom routing sample interval: %s\n' "${axiom_routing_sample_ms}" >&2; exit 2 ;;
esac
case ${fast_rss_sample_ms} in
  ''|*[!0-9]*) printf 'invalid fast RSS sample interval: %s\n' "${fast_rss_sample_ms}" >&2; exit 2 ;;
esac
if (( axiom_routing_sample_ms == 0 )); then
  printf 'Axiom routing sample interval must be positive\n' >&2
  exit 2
fi
case ${fiocal_duration} in
  ''|*[!0-9]*) printf 'invalid fio calibration duration: %s\n' "${fiocal_duration}" >&2; exit 2 ;;
esac
case ${fiocal_combined_duration} in
  ''|*[!0-9]*) printf 'invalid fio combined duration: %s\n' "${fiocal_combined_duration}" >&2; exit 2 ;;
esac
if [[ -n ${fiocal_dev_file} ]] &&
   (( fiocal_duration == 0 || fiocal_combined_duration == 0 )); then
  printf 'fio calibration durations must be positive\n' >&2
  exit 2
fi
hard_nofile_limit=$(ulimit -Hn)
if [[ ${hard_nofile_limit} != unlimited ]] && (( nofile_limit > hard_nofile_limit )); then
  printf 'requested open-file limit exceeds hard limit: requested=%s hard=%s\n' \
    "${nofile_limit}" "${hard_nofile_limit}" >&2
  exit 2
fi
current_nofile_limit=$(ulimit -Sn)
if [[ ${current_nofile_limit} != unlimited ]] && (( current_nofile_limit < nofile_limit )); then
  if ! ulimit -Sn "${nofile_limit}"; then
    printf 'unable to raise open-file limit: requested=%s current=%s hard=%s\n' \
      "${nofile_limit}" "${current_nofile_limit}" "${hard_nofile_limit}" >&2
    exit 2
  fi
fi
effective_nofile_limit=$(ulimit -Sn)
if (( plan_count == 0 )); then
  printf 'benchmark plan must contain at least one ENGINE:WORKLOAD arm\n' >&2
  exit 2
fi
for plan_arm in "${plan[@]}"; do
  case ${plan_arm} in
    AXIOM:A|AXIOM:B|AXIOM:C|AXIOM:D|AXIOM:F|ROCKS:A|ROCKS:B|ROCKS:C|ROCKS:D|ROCKS:F) ;;
    *) printf 'invalid benchmark plan arm: %s\n' "${plan_arm}" >&2; exit 2 ;;
  esac
done
if (( start_arm < 1 || start_arm > plan_count )); then
  printf 'start arm must be in [1,%s]: %s\n' "${plan_count}" "${start_arm}" >&2
  exit 2
fi
if [[ ! -x ${axiom_binary} || ! -x ${rocks_binary} || ! -f ${workload_file} ]]; then
  printf 'missing benchmark input\naxiom_binary=%s\nrocks_binary=%s\nworkload=%s\n' \
    "${axiom_binary}" "${rocks_binary}" "${workload_file}" >&2
  exit 2
fi
if (( fast_rss_sample_ms > 0 )) && [[ ! -f ${fast_rss_sampler} ]]; then
  printf 'missing fast RSS sampler: %s\n' "${fast_rss_sampler}" >&2
  exit 2
fi
if (( fast_rss_sample_ms > 0 )) && [[ ! -x ${smaps_reporter} ]]; then
  printf 'missing smaps reporter: %s\n' "${smaps_reporter}" >&2
  exit 2
fi
if [[ ! -x ${measurement_guard} ]]; then
  printf 'missing measurement guard: %s\n' "${measurement_guard}" >&2
  exit 2
fi

if [[ ! -e ${matrix_status} && ! -e ${summary} ]]; then
  mkdir -p "${result_dir}"
  printf 'engine\tworkload\tload_threads\trun_threads\tload_s\tload_txn_s\trun_s\trun_txn_s\tcleanup_s\tsettled_txn_s\tmax_rss_kib\tdb_kib\tread_iops\tread_mib_s\tread_await_ms\twrite_iops\twrite_mib_s\twrite_await_ms\tavg_queue\tdisk_util_pct\n' \
    > "${summary}"
elif [[ ! -e ${matrix_status} || ! -e ${summary} ]]; then
  printf 'incomplete matrix state: %s\n' "${result_dir}" >&2
  exit 2
elif (( start_arm == 1 )); then
  printf 'refusing existing matrix state: %s\n' "${result_dir}" >&2
  exit 2
fi

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
repo_diff_sha256=$(git -C "${repo_root}" diff --binary | sha256sum | awk '{print $1}')
axiom_binary_sha256=$(sha256sum "${axiom_binary}" | awk '{print $1}')
rocks_binary_sha256=$(sha256sum "${rocks_binary}" | awk '{print $1}')
fast_rss_sampler_sha256=$(sha256sum "${fast_rss_sampler}" | awk '{print $1}')
smaps_reporter_sha256=$(sha256sum "${smaps_reporter}" | awk '{print $1}')

write_matrix_status() {
  local state=$1 engine=$2 workload=$3 arm=$4
  {
    printf 'state=%s\nengine=%s\nworkload=%s\narm=%s\nupdated_utc=%s\n' \
      "${state}" "${engine}" "${workload}" "${arm}" "$(date -u +%FT%TZ)"
    printf 'records=%s\noperations=%s\n' "${records}" "${operations}"
    printf 'start_arm=%s\n' "${start_arm}"
    printf 'plan=%s\n' "${plan_spec}"
    printf 'axiom_load_threads=%s\naxiom_run_threads=%s\n' \
      "${axiom_load_threads}" "${axiom_run_threads}"
    printf 'rocks_load_threads=%s\nrocks_run_threads=%s\n' \
      "${rocks_load_threads}" "${rocks_run_threads}"
    printf 'axiom_pipeline_budget_bytes=%s\ndelete_database_after_arm=%s\n' \
      "${axiom_pipeline_budget_bytes}" "${delete_database_after_arm}"
    printf 'axiom_resident_pipeline_budget_bytes=%s\n' \
      "${axiom_resident_pipeline_budget_bytes}"
    printf 'axiom_l0_max_generations=%s\n' "${axiom_l0_max_generations}"
    printf 'axiom_l0_full_speed_generations=%s\n' \
      "${axiom_l0_full_speed_generations}"
    printf 'axiom_delayed_write_bytes_per_sec=%s\n' \
      "${axiom_delayed_write_bps}"
    printf 'axiom_memory_sample_ms=%s\n' "${axiom_memory_sample_ms}"
    printf 'axiom_routing_sample_ms=%s\n' "${axiom_routing_sample_ms}"
    printf 'fast_rss_sample_ms=%s\n' "${fast_rss_sample_ms}"
    printf 'measurement_policy=no-ptrace-or-intrusive-profilers\n'
    printf 'fiocal_dev_file=%s\nfiocal_duration=%s\nfiocal_combined_duration=%s\n' \
      "${fiocal_dev_file:-disabled}" "${fiocal_duration}" \
      "${fiocal_combined_duration}"
    printf 'nofile_limit=%s\n' "${effective_nofile_limit}"
    printf 'record_shape=8-byte-key+120-byte-value\n'
    printf 'lifecycle=fresh-load-immediately-followed-by-run-same-process\n'
    printf 'result_dir=%s\nrepo_commit=%s\nrepo_diff_sha256=%s\n' \
      "${result_dir}" "${repo_commit}" "${repo_diff_sha256}"
    printf 'axiom_binary_sha256=%s\nrocks_binary_sha256=%s\n' \
      "${axiom_binary_sha256}" "${rocks_binary_sha256}"
    printf 'fast_rss_sampler_sha256=%s\n' "${fast_rss_sampler_sha256}"
    printf 'smaps_reporter_sha256=%s\n' "${smaps_reporter_sha256}"
  } > "${matrix_status}"
}

run_fiocal() {
  local tag=$1 output=$2
  [[ -z ${fiocal_dev_file} ]] && return 0
  if pgrep -x ycsb >/dev/null || pgrep -x axiom-cpp >/dev/null ||
     pgrep -x fio >/dev/null; then
    printf 'refusing fio calibration while benchmark or fio process is active: tag=%s\n' \
      "${tag}" >&2
    return 2
  fi
  if ! env DEV_FILE="${fiocal_dev_file}" DUR="${fiocal_duration}" \
      DURC="${fiocal_combined_duration}" \
      "${repo_root}/bench/fiocal.sh" "${tag}" > "${output}" 2>&1; then
    printf 'fio calibration failed: tag=%s log=%s\n' "${tag}" "${output}" >&2
    return 2
  fi
  if ! grep -Eq '^FIOCAL ' "${output}"; then
    printf 'fio calibration produced no result: tag=%s log=%s\n' \
      "${tag}" "${output}" >&2
    return 2
  fi
  tail -n 1 "${output}"
}

workload_mix() {
  case $1 in
    A) printf '0.50 0.50 0.00 0.00 zipfian' ;;
    B) printf '0.95 0.05 0.00 0.00 zipfian' ;;
    C) printf '1.00 0.00 0.00 0.00 zipfian' ;;
    D) printf '0.95 0.00 0.00 0.05 latest' ;;
    F) printf '0.50 0.00 0.50 0.00 zipfian' ;;
    *) return 1 ;;
  esac
}

metric_value() {
  local line=$1 key=$2
  awk -v key="${key}" '{
    for (i = 1; i <= NF; ++i) {
      split($i, pair, "=")
      if (pair[1] == key) {
        print pair[2]
        exit
      }
    }
  }' <<< "${line}"
}

run_arm() {
  local engine=$1 workload=$2 arm=$3
  local read update rmw insert distribution
  read -r read update rmw insert distribution <<< "$(workload_mix "${workload}")"

  local binary load_threads arm_run_threads database
  if [[ ${engine} == AXIOM ]]; then
    binary=${axiom_binary}
    load_threads=${axiom_load_threads}
    arm_run_threads=${axiom_run_threads}
    database=${payload_root}/axiom-runs/ycsb-postload-${records}-aligned-loadt${load_threads}-runt${arm_run_threads}-${run_version}-${workload}
  else
    binary=${rocks_binary}
    load_threads=${rocks_load_threads}
    arm_run_threads=${rocks_run_threads}
    database=${payload_root}/rocks-runs/ycsb-postload-${records}-aligned-loadt${load_threads}-runt${arm_run_threads}-${run_version}-${workload}
  fi

  local arm_dir=${result_dir}/${engine}-${workload}
  local log=${arm_dir}/load-run.log
  local time_log=${arm_dir}/load-run.time
  local iostat_log=${arm_dir}/load-run.iostat
  local resource_log=${arm_dir}/load-run-resources.tsv
  local fast_rss_log=${arm_dir}/fast-rss-samples.tsv
  local fast_rss_peak_prefix=${arm_dir}/fast-rss-peak
  local fast_rss_peak_report=${arm_dir}/fast-rss-peak.breakdown.tsv
  local measurement_guard_status=${arm_dir}/measurement-validity.status
  local status=${arm_dir}/load-run.status
  local fiocal_pre_log=${arm_dir}/fiocal-pre.log
  local fiocal_post_log=${arm_dir}/fiocal-post.log

  if [[ -e ${database} || -e ${status} ]]; then
    printf 'refusing non-fresh arm: database=%s status=%s\n' \
      "${database}" "${status}" >&2
    return 2
  fi
  local available_bytes
  available_bytes=$(df -B1 --output=avail "${payload_root}" | tail -n 1 | tr -d ' ')
  if (( available_bytes < min_available_bytes )); then
    printf 'available bytes below required floor before %s-%s: available=%s required=%s\n' \
      "${engine}" "${workload}" "${available_bytes}" "${min_available_bytes}" >&2
    return 2
  fi
  mkdir -p "${arm_dir}"
  if ! run_fiocal "arm${arm}-${engine}-${workload}-pre" \
      "${fiocal_pre_log}"; then
    return 2
  fi

  local -a common=(
    "${binary}" -db "$( [[ ${engine} == AXIOM ]] && printf axiom || printf rocksdb )"
    -threads "${arm_run_threads}" -P "${workload_file}"
    -p loadthreadcount="${load_threads}" -p runthreadcount="${arm_run_threads}"
    -p recordcount="${records}" -p operationcount="${operations}"
    -p readproportion="${read}" -p updateproportion="${update}"
    -p readmodifywriteproportion="${rmw}" -p insertproportion="${insert}"
    -p scanproportion=0 -p requestdistribution="${distribution}"
    -p measurementtype=hdrhistogram -s
  )
  local -a command
  if [[ ${engine} == AXIOM ]]; then
    command=(
      env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1
      AXIOM_PACE_COMPENSATE=1 AXIOM_WAL_FSYNC_MS=5
      AXIOM_TRLMAP_PARALLEL_REMOVE=1
      "${common[@]}"
      -p axiom.dbpath="${database}" -p axiom.disable_wal=false
      -p axiom.wal_max_bytes=65536 -p axiom.wal_max_entries=1000
      -p axiom.size_tiered=true -p axiom.fused_l0_promotion=false
      -p axiom.coalesced_l0_flush=false
      -p axiom.memtable_shards=32 -p axiom.adaptive_memtable_shards=true
      -p axiom.memtable_bytes=11960320
      -p axiom.memtable_pipeline_budget_bytes="${axiom_pipeline_budget_bytes}"
      -p axiom.resident_pipeline_budget_bytes="${axiom_resident_pipeline_budget_bytes}"
      -p axiom.memtable_expected_entry_bytes=128
      -p axiom.max_immutable_memtable_sets=4
      -p axiom.l0_max_generations="${axiom_l0_max_generations}"
      -p axiom.l0_full_speed_generations="${axiom_l0_full_speed_generations}"
      -p axiom.delayed_write_bytes_per_sec="${axiom_delayed_write_bps}"
      -p axiom.flush_backlog_slowdown_sets=2
      -p axiom.flush_backlog_stop_sets=4
      -p axiom.adaptive_memtable_bytes=0
      -p axiom.flush_threads=8 -p axiom.flush_sort_threads=0
      -p axiom.compaction_threads=4 -p axiom.merge_partitions=2
      -p axiom.k_l0=8 -p axiom.k_general=8
      -p axiom.malloc_trim_interval_ms=1000
      -p axiom.trlmap_governor_fill=0.785
      -p axiom.trlmap_governor_fpr=0.05
      -p axiom.trlmap_governor_poll_ms=100
      -p axiom.routing_sample_ms="${axiom_routing_sample_ms}"
      -p axiom.routing_samples_path="${arm_dir}/routing-samples.tsv"
      -p axiom.memory_sample_ms="${axiom_memory_sample_ms}"
      -p axiom.memory_samples_path="${arm_dir}/memory-samples.tsv"
      -p axiom.debug_misses=0 -p axiom.align_small_records=true
      -load -run
    )
  else
    command=(
      "${common[@]}"
      -p rocksdb.dbname="${database}" -p rocksdb.destroy=false
      -p rocksdb.preset=meta_direct_nocache
      -p rocksdb.block_size="${rocks_block_size}"
      -p rocksdb.block_align="${rocks_block_align}"
      -p rocksdb.max_background_jobs="${rocks_background_jobs}"
      -p rocksdb.max_subcompactions="${rocks_subcompactions}"
      -p rocksdb.enable_pipelined_write=true
      -p rocksdb.max_open_files=-1
      -p rocksdb.write_thread_max_yield_usec="${rocks_writer_yield_usec}"
      -p rocksdb.write_thread_slow_yield_usec="${rocks_slow_yield_usec}"
      -p rocksdb.wal_bytes_per_sync="${rocks_wal_bytes_per_sync}"
      -p rocksdb.sync=false -p rocksdb.wait_for_compact_on_cleanup=true
      -load -run
    )
  fi

  write_matrix_status RUNNING "${engine}" "${workload}" "${arm}"
  {
    printf 'state=RUNNING\nstarted_utc=%s\nengine=%s\nworkload=%s\narm=%s\n' \
      "$(date -u +%FT%TZ)" "${engine}" "${workload}" "${arm}"
    printf 'database=%s\nrecords=%s\noperations=%s\nload_threads=%s\nrun_threads=%s\n' \
      "${database}" "${records}" "${operations}" "${load_threads}" "${arm_run_threads}"
    if [[ ${engine} == AXIOM ]]; then
      printf 'axiom_l0_max_generations=%s\n' "${axiom_l0_max_generations}"
      printf 'axiom_l0_full_speed_generations=%s\n' \
        "${axiom_l0_full_speed_generations}"
      printf 'axiom_delayed_write_bytes_per_sec=%s\n' \
        "${axiom_delayed_write_bps}"
      printf 'axiom_memory_sample_ms=%s\n' "${axiom_memory_sample_ms}"
      printf 'axiom_routing_sample_ms=%s\n' "${axiom_routing_sample_ms}"
    fi
    printf 'fast_rss_sample_ms=%s\n' "${fast_rss_sample_ms}"
    printf 'measurement_policy=no-ptrace-or-intrusive-profilers\n'
    printf 'lifecycle=fresh-load-immediately-followed-by-run-same-process\n'
  } > "${status}"
  {
    printf 'engine=%s workload=%s arm=%s record_shape=8-byte-key+120-byte-value\n' \
      "${engine}" "${workload}" "${arm}"
    printf 'records=%s operations=%s load_threads=%s run_threads=%s\n' \
      "${records}" "${operations}" "${load_threads}" "${arm_run_threads}"
    printf 'mix=read:%s,update:%s,rmw:%s,insert:%s distribution=%s\n' \
      "${read}" "${update}" "${rmw}" "${insert}" "${distribution}"
    printf 'database=%s\nrepo_commit=%s repo_diff_sha256=%s\ncommand=' \
      "${database}" "${repo_commit}" "${repo_diff_sha256}"
    printf '%q ' "${command[@]}"
    printf '\n'
  } > "${log}"
  printf 'utc\tengine\tworkload\tpid\trss_kib\trss_anon_kib\trss_file_kib\tdb_kib\tread_bytes\twrite_bytes\tfs_avail_bytes\n' \
    > "${resource_log}"

  iostat -y -x -d -m 1 > "${iostat_log}" 2>&1 &
  local iostat_pid=$!
  /usr/bin/time -v -o "${time_log}" "${command[@]}" >> "${log}" 2>&1 &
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
    printf 'benchmark child unavailable; timer exit=%s\n' "${early_rc}" >> "${log}"
    return "${early_rc}"
  fi

  local fast_rss_pid=
  if (( fast_rss_sample_ms > 0 )); then
    /usr/bin/bash "${fast_rss_sampler}" \
      "${pid}" "${fast_rss_log}" "${fast_rss_sample_ms}" \
      "${fast_rss_peak_prefix}" &
    fast_rss_pid=$!
  fi

  /usr/bin/bash "${measurement_guard}" "${pid}" \
    "${measurement_guard_status}" 1 &
  local measurement_guard_pid=$!

  local tick=0
  while kill -0 "${pid}" 2>/dev/null; do
    local rss anon file read_bytes write_bytes db_kib fs_avail phase progress
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    read_bytes=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    write_bytes=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    db_kib=$(du -sk "${database}" 2>/dev/null | awk '{print $1}')
    fs_avail=$(df -B1 --output=avail "${payload_root}" | tail -n 1 | tr -d ' ')
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$(date -u +%FT%TZ)" "${engine}" "${workload}" "${pid}" \
      "${rss:-0}" "${anon:-0}" "${file:-0}" "${db_kib:-0}" \
      "${read_bytes:-0}" "${write_bytes:-0}" "${fs_avail}" >> "${resource_log}"
    tick=$((tick + 1))
    if (( tick % 6 == 0 )); then
      phase=$(awk '/^Load runtime\(sec\):/{phase="run"} /^Run runtime\(sec\):/{phase="cleanup"} END{print phase}' "${log}")
      progress=$(tail -n 120 "${log}" | awk '/ sec: [0-9]+ operations;/{line=$0} END{print line}')
      printf '[postload-progress] arm=%s engine=%s workload=%s elapsed=%ss phase=%s rss_kib=%s db_kib=%s latest=%s\n' \
        "${arm}" "${engine}" "${workload}" "$((tick * 5))" \
        "${phase:-load}" "${rss:-0}" "${db_kib:-0}" "${progress:-none}"
    fi
    sleep 5
  done

  wait "${timer_pid}"
  local rc=$?
  local measurement_guard_rc=0
  wait "${measurement_guard_pid}" || measurement_guard_rc=$?
  if [[ -n ${fast_rss_pid} ]]; then
    wait "${fast_rss_pid}" 2>/dev/null || true
  fi
  if (( fast_rss_sample_ms > 0 )) &&
     [[ -s ${fast_rss_peak_prefix}.smaps ]]; then
    "${smaps_reporter}" "${fast_rss_peak_prefix}.smaps" \
      > "${fast_rss_peak_report}"
  fi
  kill "${iostat_pid}" 2>/dev/null || true
  wait "${iostat_pid}" 2>/dev/null || true
  if ! run_fiocal "arm${arm}-${engine}-${workload}-post" \
      "${fiocal_post_log}"; then
    return 2
  fi

  local load_s load_ops load_txn_s run_s run_ops run_txn_s cleanup_s settled_txn_s
  load_s=$(awk '/^Load runtime\(sec\):/{print $3}' "${log}" | tail -1)
  load_ops=$(awk '/^Load operations\(ops\):/{print $3}' "${log}" | tail -1)
  load_txn_s=$(awk '/^Load throughput\(ops\/sec\):/{print $3}' "${log}" | tail -1)
  run_s=$(awk '/^Run runtime\(sec\):/{print $3}' "${log}" | tail -1)
  run_ops=$(awk '/^Run operations\(ops\):/{print $3}' "${log}" | tail -1)
  run_txn_s=$(awk '/^Run throughput\(ops\/sec\):/{print $3}' "${log}" | tail -1)
  cleanup_s=$(awk '/^Run cleanup\(sec\):/{print $3}' "${log}" | tail -1)
  settled_txn_s=missing
  if [[ -n ${run_s} && -n ${cleanup_s} ]]; then
    settled_txn_s=$(awk -v n="${operations}" -v run="${run_s}" \
      -v cleanup="${cleanup_s}" 'BEGIN {printf "%.2f", n/(run+cleanup)}')
  fi

  local disk_all disk_run max_rss_kib db_kib
  disk_all=$(awk -v dev="${device}" '$1==dev && $NF<=100.10 {n++;u+=$NF;if($NF>peak)peak=$NF} END{if(n)printf "samples=%d avg_util_pct=%.2f peak_util_pct=%.2f",n,u/n,peak}' "${iostat_log}")
  disk_run=$(awk -v dev="${device}" -v loadsec="${load_s:-0}" -v runsec="${run_s:-0}" '
    $1==dev {
      sample++; first=int(loadsec)+3; last=int(loadsec+runsec)-2
      if(sample>=first && sample<=last && $NF<=100.10) {
        n++;ri+=$2;rm+=$3;ra+=$6;wi+=$8;wm+=$9;wa+=$12
        q+=$(NF-1);u+=$NF;if($NF>peak)peak=$NF
      }
    }
    END{if(n)printf "samples=%d read_iops=%.2f read_mib_s=%.2f read_await_ms=%.3f write_iops=%.2f write_mib_s=%.2f write_await_ms=%.3f avg_queue=%.2f util_pct=%.2f peak_util_pct=%.2f",n,ri/n,rm/n,ra/n,wi/n,wm/n,wa/n,q/n,u/n,peak}
  ' "${iostat_log}")
  max_rss_kib=$(awk -F: '/Maximum resident set size/{gsub(/^[[:space:]]+/,"",$2);print $2}' "${time_log}")
  db_kib=$(du -sk "${database}" 2>/dev/null | awk '{print $1}')
  local fast_rss_samples=0 fast_rss_max_kib=disabled fast_rss_max_hwm_kib=disabled
  if (( fast_rss_sample_ms > 0 )) && [[ -f ${fast_rss_log} ]]; then
    read -r fast_rss_samples fast_rss_max_kib fast_rss_max_hwm_kib < <(
      awk -F'\t' 'NR > 1 {
        count++
        if ($6 + 0 > rss) rss = $6 + 0
        if ($7 + 0 > hwm) hwm = $7 + 0
      } END { print count + 0, rss + 0, hwm + 0 }' "${fast_rss_log}"
    )
  fi

  local gate=COMPLETE reason=none
  if [[ ${rc} -ne 0 ]]; then gate=FAILED; reason=benchmark_exit_${rc}; fi
  if [[ ${measurement_guard_rc} -ne 0 ]] ||
     ! grep -Fqx 'state=VALID_COMPLETE' "${measurement_guard_status}"; then
    gate=FAILED; reason=intrusive_profiler_detected
  fi
  if [[ ${load_ops:-missing} != "${records}" ]]; then gate=FAILED; reason=load_count; fi
  if [[ ${run_ops:-missing} != "${operations}" ]]; then gate=FAILED; reason=run_count; fi
  if grep -Eq 'FATAL|READ-FAILED|INSERT-FAILED|UPDATE-FAILED|status=incomplete|Caught exception' "${log}"; then
    gate=FAILED; reason=fatal_or_operation_failure
  fi
  if [[ ${engine} == AXIOM ]] && ! grep -Fq 'K_FIELD_DRIFT_LEVELS=0' "${log}"; then
    gate=FAILED; reason=k_field_drift
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! grep -Fq " l0_max_generations=${axiom_l0_max_generations}" "${log}"; then
    gate=FAILED; reason=l0_generation_config
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! grep -Fq " l0_full_speed_generations=${axiom_l0_full_speed_generations}" "${log}"; then
    gate=FAILED; reason=l0_full_speed_generation_config
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! grep -Eq '^\[axiom-l0-debt\] phase=settled .*peak_generations=[0-9]+' "${log}"; then
    gate=FAILED; reason=l0_debt_diagnostics
  fi
  if [[ ${engine} == AXIOM ]] && (( axiom_memory_sample_ms > 0 )) &&
     ! grep -Eq '^\[axiom-memory-ledger-settled\] ' "${log}"; then
    gate=FAILED; reason=memory_ledger_missing
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! grep -Eq '^\[axiom-routing-segpeak\].*physical_accounting_valid=1.*numerator=rinne-smaps-rss\+topology-physical-footprint\+route-scratch-reserved.*map_reservations_in_numerator=0' "${log}"; then
    gate=FAILED; reason=trlmap_seg_physical_accounting
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! grep -Eq '^\[axiom-routing-memory\].*physical_accounting_valid=1.*numerator=rinne-smaps-rss\+topology-physical-footprint\+route-scratch-reserved.*map_reservations_in_numerator=0' "${log}"; then
    gate=FAILED; reason=trlmap_settled_physical_accounting
  fi
  if [[ ${engine} == AXIOM ]] &&
     ! awk -F'\t' '
       NR == 1 {
         columns = NF
         for (i = 1; i <= NF; ++i) {
           if ($i == "rinne_rss_bytes") rinne = 1
           if ($i == "topology_allocation_bytes") topology = 1
           if ($i == "route_scratch_reserved_bytes") scratch = 1
           if ($i == "route_memory_accounting_stable") stable = 1
           if ($i == "bucket_metadata_allocation_bytes") bmeta = 1
           if ($i == "bucket_metadata_accounting_stable") bmeta_stable = 1
           if ($i == "run_metadata_io_allocation_bytes") runmeta = 1
           if ($i == "run_metadata_io_accounting_stable") runmeta_stable = 1
           if ($i == "bpe_without_fences") bpe = 1
         }
         next
       }
       NF != columns { bad = 1 }
       END {
         exit (NR < 2 || bad || !rinne || !topology || !scratch ||
               !stable || !bmeta || !bmeta_stable || !runmeta ||
               !runmeta_stable || !bpe)
       }
     ' "${arm_dir}/routing-samples.tsv" 2>/dev/null; then
    gate=FAILED; reason=routing_physical_schema
  fi
  if [[ ${engine} == AXIOM ]] && (( axiom_memory_sample_ms > 0 )) &&
     ! awk -F'\t' '
       NR == 1 {
         columns = NF
         for (i = 1; i <= NF; ++i) {
           if ($i == "routing_route_scratch_reserved_bytes") scratch = 1
           if ($i == "routing_route_memory_stable") stable = 1
           if ($i == "physical_rss_reconciliation_gap_kib") rss_gap = i
           if ($i == "physical_va_reconciliation_gap_kib") va_gap = i
           if ($i == "glibc_nonmain_arena_rss_kib") glibc_arena = 1
           if ($i == "thread_stacks_rss_kib") stacks = 1
           if ($i == "axiom_memtable_aux_rss_kib") memtable_aux = 1
           if ($i == "axiom_reader_work_rss_kib") reader_work = 1
           if ($i == "axiom_wal_buffers_rss_kib") wal_buffers = 1
           if ($i == "axiom_flush_work_rss_kib") flush_work = 1
           if ($i == "axiom_compaction_work_rss_kib") compaction_work = 1
           if ($i == "axiom_route_scratch_rss_kib") route_scratch = 1
           if ($i == "axiom_trl_work_rss_kib") trl_work = 1
           if ($i == "anonymous_rw_large_rss_kib") anon_large = 1
           if ($i == "anonymous_rw_medium_rss_kib") anon_medium = 1
           if ($i == "anonymous_rw_small_rss_kib") anon_small = 1
           if ($i == "bucket_metadata_heap_current_chunk_bytes") bucket_chunks = 1
           if ($i == "bucket_metadata_malloc_pair_stable") bucket_stable = i
           if ($i == "tracked_heap_total_current_chunk_bytes") tracked_total = 1
           if ($i == "route_direct_scratch_heap_current_chunk_bytes") route_direct = 1
           if ($i == "route_producer_staging_heap_current_chunk_bytes") route_staging = 1
           if ($i == "run_metadata_io_heap_current_chunk_bytes") run_metadata = 1
           if ($i == "routing_bucket_metadata_allocation_bytes") routing_bmeta = 1
           if ($i == "routing_run_metadata_io_allocation_bytes") routing_runmeta = 1
           if ($i == "routing_bucket_metadata_stable") routing_bmeta_stable = 1
           if ($i == "routing_run_metadata_io_stable") routing_runmeta_stable = 1
           if ($i == "bucket_metadata_fence_image_current_chunk_bytes") fence_images = 1
           if ($i == "malloc_attribution_pair_stable") attribution_stable = i
           if ($i == "malloc_inuse_residual_after_attributed_chunks") malloc_residual = 1
           if ($i == "malloc_arena_vma_exact") arena_exact = i
         }
         next
       }
       NF != columns { bad = 1 }
       rss_gap && $rss_gap != 0 { bad = 1 }
       va_gap && $va_gap != 0 { bad = 1 }
       arena_exact && $arena_exact == 1 { saw_arena_exact = 1 }
       bucket_stable && $bucket_stable == 1 { saw_bucket_stable = 1 }
       attribution_stable && $attribution_stable == 1 { saw_attribution_stable = 1 }
       END {
         exit (NR < 3 || bad || !scratch || !stable || !rss_gap || !va_gap ||
               !glibc_arena || !stacks || !anon_large || !anon_medium ||
               !anon_small || !memtable_aux || !reader_work || !wal_buffers ||
               !flush_work || !compaction_work || !route_scratch ||
               !trl_work || !arena_exact ||
               !bucket_chunks || !bucket_stable || !malloc_residual ||
               !tracked_total || !route_direct || !route_staging ||
               !run_metadata || !routing_bmeta || !routing_runmeta ||
               !routing_bmeta_stable || !routing_runmeta_stable ||
               !fence_images || !attribution_stable ||
               !saw_arena_exact || !saw_bucket_stable ||
               !saw_attribution_stable)
       }
     ' "${arm_dir}/memory-samples.tsv" 2>/dev/null; then
    gate=FAILED; reason=memory_ledger_schema
  fi
  if [[ ${engine} == ROCKS ]] && ! grep -Eq '\[rocksdb\] WaitForCompact.*status=OK' "${log}"; then
    gate=FAILED; reason=cleanup_wait_for_compact
  fi
  if (( fast_rss_sample_ms > 0 )) &&
     ! awk -F'\t' '
       NR == 1 {
         valid = ($1 == "sequence" && $2 == "unix_us" &&
                  $3 == "elapsed_ms" && $4 == "capture_us" &&
                  $5 == "pid" && $6 == "vmrss_kib" &&
                  $7 == "vmhwm_kib" && $8 == "rssanon_kib" &&
                  $9 == "rssfile_kib" && $10 == "rssshmem_kib")
         next
       }
       NF != 10 { bad = 1 }
       { samples++ }
       END { exit (!valid || bad || samples < 1) }
     ' "${fast_rss_log}" 2>/dev/null; then
    gate=FAILED; reason=fast_rss_samples
  fi
  if (( fast_rss_sample_ms > 0 )) &&
     { [[ ! -s ${fast_rss_peak_prefix}.smaps ]] ||
       [[ ! -s ${fast_rss_peak_prefix}.status-before ]] ||
       [[ ! -s ${fast_rss_peak_prefix}.status-after ]] ||
       [[ ! -s ${fast_rss_peak_prefix}.meta ]]; }; then
    gate=FAILED; reason=fast_rss_peak_snapshot
  fi
  if (( fast_rss_sample_ms > 0 )) &&
     { [[ ! -s ${fast_rss_peak_report} ]] ||
       ! grep -Fq $'reconciliation\trss_gap_kib=0\tva_gap_kib=0\tvalid=1' \
         "${fast_rss_peak_report}"; }; then
    gate=FAILED; reason=fast_rss_peak_accounting
  fi

  if [[ ${gate} == COMPLETE && ${delete_database_after_arm} == true ]]; then
    case ${database} in
      "${payload_root}"/axiom-runs/*|"${payload_root}"/rocks-runs/*) ;;
      *) gate=FAILED; reason=unsafe_payload_cleanup_target ;;
    esac
    if [[ ${gate} == COMPLETE ]]; then
      if [[ ! -d ${database} || -L ${database} ]]; then
        gate=FAILED; reason=invalid_payload_cleanup_target
      elif ! find "${database}" -xdev -mindepth 1 -delete || ! rmdir "${database}"; then
        gate=FAILED; reason=payload_cleanup_failed
      else
        printf '[postload-payload-deleted] arm=%s engine=%s workload=%s database=%s db_kib=%s\n' \
          "${arm}" "${engine}" "${workload}" "${database}" "${db_kib}"
      fi
    fi
  fi

  {
    printf 'state=%s\nreason=%s\nexit=%s\nfinished_utc=%s\n' \
      "${gate}" "${reason}" "${rc}" "$(date -u +%FT%TZ)"
    printf 'engine=%s\nworkload=%s\narm=%s\ndatabase=%s\n' \
      "${engine}" "${workload}" "${arm}" "${database}"
    printf 'records=%s\noperations=%s\nload_threads=%s\nrun_threads=%s\n' \
      "${records}" "${operations}" "${load_threads}" "${arm_run_threads}"
    printf 'load_seconds=%s\nload_throughput_txn_s=%s\n' \
      "${load_s:-missing}" "${load_txn_s:-missing}"
    printf 'run_seconds=%s\nrun_throughput_txn_s=%s\ncleanup_seconds=%s\nsettled_throughput_txn_s=%s\n' \
      "${run_s:-missing}" "${run_txn_s:-missing}" \
      "${cleanup_s:-missing}" "${settled_txn_s}"
    printf 'max_rss_kib=%s\ndb_kib=%s\nall_phases_%s\nrun_%s\n' \
      "${max_rss_kib:-missing}" "${db_kib:-missing}" "${disk_all}" "${disk_run}"
    printf 'fast_rss_sample_ms=%s\nfast_rss_sample_count=%s\n' \
      "${fast_rss_sample_ms}" "${fast_rss_samples}"
    printf 'fast_rss_max_kib=%s\nfast_rss_max_hwm_kib=%s\n' \
      "${fast_rss_max_kib}" "${fast_rss_max_hwm_kib}"
    printf 'measurement_guard_status=%s\nmeasurement_guard_exit=%s\n' \
      "${measurement_guard_status}" "${measurement_guard_rc}"
    printf 'log=%s\ntime_log=%s\niostat=%s\nresources=%s\nfast_rss_samples=%s\n' \
      "${log}" "${time_log}" "${iostat_log}" "${resource_log}" \
      "${fast_rss_log}"
    if (( fast_rss_sample_ms > 0 )); then
      printf 'fast_rss_peak_smaps=%s\nfast_rss_peak_meta=%s\n' \
        "${fast_rss_peak_prefix}.smaps" "${fast_rss_peak_prefix}.meta"
      printf 'fast_rss_peak_breakdown=%s\n' "${fast_rss_peak_report}"
    fi
    if [[ ${engine} == AXIOM ]] && (( axiom_memory_sample_ms > 0 )); then
      printf 'memory_samples=%s\n' "${arm_dir}/memory-samples.tsv"
    fi
    if [[ -n ${fiocal_dev_file} ]]; then
      printf 'fiocal_pre=%s\nfiocal_post=%s\n' \
        "${fiocal_pre_log}" "${fiocal_post_log}"
    fi
  } > "${status}"

  local samples read_iops read_mib read_await write_iops write_mib write_await avg_queue util
  samples=$(metric_value "${disk_run}" samples)
  read_iops=$(metric_value "${disk_run}" read_iops)
  read_mib=$(metric_value "${disk_run}" read_mib_s)
  read_await=$(metric_value "${disk_run}" read_await_ms)
  write_iops=$(metric_value "${disk_run}" write_iops)
  write_mib=$(metric_value "${disk_run}" write_mib_s)
  write_await=$(metric_value "${disk_run}" write_await_ms)
  avg_queue=$(metric_value "${disk_run}" avg_queue)
  util=$(metric_value "${disk_run}" util_pct)
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "${engine}" "${workload}" "${load_threads}" "${arm_run_threads}" \
    "${load_s:-missing}" "${load_txn_s:-missing}" "${run_s:-missing}" \
    "${run_txn_s:-missing}" "${cleanup_s:-missing}" "${settled_txn_s}" \
    "${max_rss_kib:-missing}" "${db_kib:-missing}" "${read_iops:-missing}" \
    "${read_mib:-missing}" "${read_await:-missing}" "${write_iops:-missing}" \
    "${write_mib:-missing}" "${write_await:-missing}" "${avg_queue:-missing}" \
    "${util:-missing}" >> "${summary}"

  printf '[postload-result] arm=%s engine=%s workload=%s state=%s load_txn_s=%s run_txn_s=%s settled_txn_s=%s rss_kib=%s fast_rss_kib=%s fast_rss_hwm_kib=%s db_kib=%s run_%s\n' \
    "${arm}" "${engine}" "${workload}" "${gate}" \
    "${load_txn_s:-missing}" "${run_txn_s:-missing}" "${settled_txn_s}" \
    "${max_rss_kib:-missing}" "${fast_rss_max_kib}" \
    "${fast_rss_max_hwm_kib}" "${db_kib:-missing}" "${disk_run}"
  [[ ${gate} == COMPLETE ]]
}

# The default plan pairs each workload immediately. A custom plan can select
# engines and workloads while retaining the same lifecycle and result format.
for ((index=start_arm-1; index<plan_count; ++index)); do
  arm=$((index + 1))
  engine=${plan[index]%%:*}
  workload=${plan[index]#*:}
  if ! run_arm "${engine}" "${workload}" "${arm}"; then
    write_matrix_status FAILED "${engine}" "${workload}" "${arm}"
    exit 1
  fi
  if [[ -n ${stop_after} && ${engine}-${workload} == "${stop_after}" ]]; then
    write_matrix_status PAUSED "${engine}" "${workload}" "${arm}"
    printf '[postload-paused] after=%s-%s result_dir=%s\n' \
      "${engine}" "${workload}" "${result_dir}"
    exit 0
  fi
done

write_matrix_status COMPLETE ALL ALL "${plan_count}"
printf '[postload-complete] result_dir=%s summary=%s\n' "${result_dir}" "${summary}"
