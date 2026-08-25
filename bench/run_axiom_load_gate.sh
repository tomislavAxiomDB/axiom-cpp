#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

if [[ $# -lt 3 || $# -gt 4 ]]; then
  printf 'usage: %s DB_DIRECTORY RECORD_COUNT RESULT_DIRECTORY [THREADS]\n' "$0" >&2
  exit 2
fi

target=$1
record_count=$2
result_dir=$3
threads=${4:-16}
routing_sample_ms=${AXIOM_ROUTING_SAMPLE_MS:-250}
parallel_remove=${AXIOM_TRLMAP_PARALLEL_REMOVE:-1}
wal_fsync_ms=${AXIOM_WAL_FSYNC_MS:-5}
wal_max_bytes=${AXIOM_WAL_MAX_BYTES:-65536}
wal_max_entries=${AXIOM_WAL_MAX_ENTRIES:-1000}
disable_wal=${AXIOM_DISABLE_WAL:-false}
align_small_records=${AXIOM_LOAD_ALIGN_SMALL_RECORDS:-false}
measurement_type=${YCSB_MEASUREMENT_TYPE:-hdrhistogram}
pace_compensate=${AXIOM_PACE_COMPENSATE:-0}
pipeline_budget_bytes=${AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES:-536870912}
max_immutable_sets=${AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS:-1}
l0_max_generations=${AXIOM_L0_MAX_GENERATIONS:-4}
l0_full_speed_generations=${AXIOM_L0_FULL_SPEED_GENERATIONS:-2}
delayed_write_bps=${AXIOM_DELAYED_WRITE_BYTES_PER_SEC:-33554432}
flush_slowdown_sets=${AXIOM_FLUSH_BACKLOG_SLOWDOWN_SETS:-2}
flush_stop_sets=${AXIOM_FLUSH_BACKLOG_STOP_SETS:-4}
flush_sort_threads=${AXIOM_FLUSH_SORT_THREADS:-0}
# Keep write-lock concurrency matched to the client count without changing the
# aggregate logical MemtableSet capacity.  The old fixed 8 x 48 MiB setting
# forced pairs of writers through each shard lock in the standard 16-thread
# load.  Override either value explicitly when reproducing an older geometry.
memtable_shards=${AXIOM_MEMTABLE_SHARDS:-${threads}}
adaptive_memtable_shards=${AXIOM_ADAPTIVE_MEMTABLE_SHARDS:-true}
fused_l0_promotion=${AXIOM_FUSED_L0_PROMOTION:-false}
coalesced_l0_flush=${AXIOM_COALESCED_L0_FLUSH:-false}
lsm_k_l0=${AXIOM_LSM_K_L0:-${AXIOM_LSM_K:-8}}
lsm_k_general=${AXIOM_LSM_K_GENERAL:-8}
memtable_set_bytes=${AXIOM_MEMTABLE_SET_BYTES:-402653184}
memtable_expected_entry_bytes=${AXIOM_MEMTABLE_EXPECTED_ENTRY_BYTES:-96}
binary=${ycsb_root}/build-axiom/ycsb
workload=${AXIOM_YCSB_WORKLOAD:-${ycsb_root}/workloads/axiom-workloada-96b}
log=${result_dir}/load-${record_count}.log
time_log=${result_dir}/load-${record_count}.time
status=${result_dir}/load-${record_count}.status

if [[ ! -x ${binary} ]]; then
  printf 'missing Axiom YCSB binary: %s\n' "${binary}" >&2
  exit 2
fi
if ! grep -aFq 'flushgate_ns=' "${binary}" ||
   ! grep -aFq 'flushid_ns=' "${binary}" ||
   ! grep -aFq '[axiom-cpu-foreground]' "${binary}" ||
   ! grep -aFq ' wal_max_bytes=' "${binary}" ||
   ! grep -aFq ' flush_stop_sets=' "${binary}" ||
   ! grep -aFq ' flush_sort_threads=' "${binary}" ||
   ! grep -aFq ' adaptive_memtable_shards=' "${binary}" ||
   ! grep -aFq ' fused_l0_promotion=' "${binary}" ||
   ! grep -aFq ' coalesced_l0_flush=' "${binary}" ||
   ! grep -aFq 'uint64be' "${binary}" ||
   ! grep -aFq '[axiom-fused-l0]' "${binary}" ||
   ! grep -aFq '[axiom-coalesced-l0]' "${binary}"; then
  printf 'stale Axiom YCSB binary (missing pipeline diagnostics); rebuild it first: %s\n' \
    "${binary}" >&2
  exit 2
fi

if [[ ! ${memtable_shards} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid memtable shard count: %s\n' "${memtable_shards}" >&2
  exit 2
fi
if [[ ${adaptive_memtable_shards} != true &&
      ${adaptive_memtable_shards} != false &&
      ${adaptive_memtable_shards} != 1 &&
      ${adaptive_memtable_shards} != 0 ]]; then
  printf 'invalid AXIOM_ADAPTIVE_MEMTABLE_SHARDS value: %s\n' \
    "${adaptive_memtable_shards}" >&2
  exit 2
fi
case ${adaptive_memtable_shards} in
  true|1) adaptive_memtable_shards_num=1 ;;
  false|0) adaptive_memtable_shards_num=0 ;;
esac
if [[ ${fused_l0_promotion} != true &&
      ${fused_l0_promotion} != false &&
      ${fused_l0_promotion} != 1 &&
      ${fused_l0_promotion} != 0 ]]; then
  printf 'invalid AXIOM_FUSED_L0_PROMOTION value: %s\n' \
    "${fused_l0_promotion}" >&2
  exit 2
fi
case ${fused_l0_promotion} in
  true|1) fused_l0_promotion_num=1 ;;
  false|0) fused_l0_promotion_num=0 ;;
esac
if [[ ${coalesced_l0_flush} != true &&
      ${coalesced_l0_flush} != false &&
      ${coalesced_l0_flush} != 1 &&
      ${coalesced_l0_flush} != 0 ]]; then
  printf 'invalid AXIOM_COALESCED_L0_FLUSH value: %s\n' \
    "${coalesced_l0_flush}" >&2
  exit 2
fi
case ${coalesced_l0_flush} in
  true|1) coalesced_l0_flush_num=1 ;;
  false|0) coalesced_l0_flush_num=0 ;;
esac
if [[ ! ${memtable_set_bytes} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid memtable set size: %s\n' "${memtable_set_bytes}" >&2
  exit 2
fi
if [[ ! ${memtable_expected_entry_bytes} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid expected memtable entry size: %s\n' \
    "${memtable_expected_entry_bytes}" >&2
  exit 2
fi
if [[ ! -f ${workload} ]]; then
  printf 'missing YCSB workload: %s\n' "${workload}" >&2
  exit 2
fi
if [[ ! ${lsm_k_l0} =~ ^[0-9]+$ ]] || (( lsm_k_l0 < 2 )); then
  printf 'invalid L0 run fanout: %s\n' "${lsm_k_l0}" >&2
  exit 2
fi
if [[ ! ${lsm_k_general} =~ ^[0-9]+$ ]] || (( lsm_k_general < 2 )); then
  printf 'invalid deeper-tier run fanout: %s\n' "${lsm_k_general}" >&2
  exit 2
fi
if [[ ! ${wal_fsync_ms} =~ ^[0-9]+$ ]]; then
  printf 'invalid WAL fsync interval: %s\n' "${wal_fsync_ms}" >&2
  exit 2
fi
if [[ ! ${wal_max_bytes} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid WAL byte threshold: %s\n' "${wal_max_bytes}" >&2
  exit 2
fi
if [[ ! ${wal_max_entries} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid WAL entry threshold: %s\n' "${wal_max_entries}" >&2
  exit 2
fi
if [[ ${disable_wal} != true && ${disable_wal} != false ]]; then
  printf 'invalid AXIOM_DISABLE_WAL value: %s\n' "${disable_wal}" >&2
  exit 2
fi
if [[ ${align_small_records} != true && ${align_small_records} != false &&
      ${align_small_records} != 1 && ${align_small_records} != 0 ]]; then
  printf 'invalid AXIOM_LOAD_ALIGN_SMALL_RECORDS value: %s\n' \
    "${align_small_records}" >&2
  exit 2
fi
if [[ ${pace_compensate} != 0 && ${pace_compensate} != 1 ]]; then
  printf 'invalid AXIOM_PACE_COMPENSATE value: %s\n' "${pace_compensate}" >&2
  exit 2
fi
if [[ ! ${pipeline_budget_bytes} =~ ^[0-9]+$ ]]; then
  printf 'invalid memtable pipeline budget: %s\n' "${pipeline_budget_bytes}" >&2
  exit 2
fi
if [[ ! ${max_immutable_sets} =~ ^[1-9][0-9]*$ ]]; then
  printf 'invalid max immutable set count: %s\n' "${max_immutable_sets}" >&2
  exit 2
fi
if [[ ! ${l0_max_generations} =~ ^[1-9][0-9]*$ ]] ||
   (( l0_max_generations > 61 )); then
  printf 'invalid L0 generation count: %s\n' "${l0_max_generations}" >&2
  exit 2
fi
if [[ ! ${l0_full_speed_generations} =~ ^[0-9]+$ ]] ||
   (( l0_full_speed_generations > 61 )); then
  printf 'invalid L0 full-speed generation count: %s\n' \
    "${l0_full_speed_generations}" >&2
  exit 2
fi
if [[ ! ${delayed_write_bps} =~ ^[0-9]+$ ]]; then
  printf 'invalid delayed write rate: %s\n' "${delayed_write_bps}" >&2
  exit 2
fi
if [[ ! ${flush_slowdown_sets} =~ ^[0-9]+$ ]]; then
  printf 'invalid flush slowdown set count: %s\n' "${flush_slowdown_sets}" >&2
  exit 2
fi
if [[ ! ${flush_stop_sets} =~ ^[0-9]+$ ]]; then
  printf 'invalid flush stop set count: %s\n' "${flush_stop_sets}" >&2
  exit 2
fi
if [[ ! ${flush_sort_threads} =~ ^[0-9]+$ ]]; then
  printf 'invalid flush sort thread count: %s\n' "${flush_sort_threads}" >&2
  exit 2
fi
case ${measurement_type} in
  hdrhistogram|basic|none) ;;
  *)
    printf 'invalid YCSB measurement type: %s\n' "${measurement_type}" >&2
    exit 2
    ;;
esac
if (( memtable_set_bytes % memtable_shards != 0 )); then
  printf 'memtable set size %s is not divisible by %s shards\n' \
    "${memtable_set_bytes}" "${memtable_shards}" >&2
  exit 2
fi
memtable_bytes_per_shard=$((memtable_set_bytes / memtable_shards))

if [[ -e ${target} ]]; then
  printf 'refusing non-fresh target: %s\n' "${target}" >&2
  exit 2
fi
mkdir -p "${result_dir}"
if [[ -e ${status} ]]; then
  printf 'refusing to replace existing status: %s\n' "${status}" >&2
  exit 2
fi

command=(
  "${binary}" -db axiom -threads "${threads}" -P "${workload}"
  -p recordcount="${record_count}"
  -p operationcount="${record_count}"
  -p axiom.dbpath="${target}"
  -p axiom.disable_wal="${disable_wal}"
  -p axiom.align_small_records="${align_small_records}"
  -p axiom.wal_max_bytes="${wal_max_bytes}"
  -p axiom.wal_max_entries="${wal_max_entries}"
  -p axiom.size_tiered=true
  -p axiom.fused_l0_promotion="${fused_l0_promotion}"
  -p axiom.coalesced_l0_flush="${coalesced_l0_flush}"
  -p axiom.memtable_shards="${memtable_shards}"
  -p axiom.adaptive_memtable_shards="${adaptive_memtable_shards}"
  -p axiom.memtable_bytes="${memtable_bytes_per_shard}"
  -p axiom.memtable_pipeline_budget_bytes="${pipeline_budget_bytes}"
  -p axiom.memtable_expected_entry_bytes="${memtable_expected_entry_bytes}"
  -p axiom.max_immutable_memtable_sets="${max_immutable_sets}"
  -p axiom.l0_max_generations="${l0_max_generations}"
  -p axiom.l0_full_speed_generations="${l0_full_speed_generations}"
  -p axiom.delayed_write_bytes_per_sec="${delayed_write_bps}"
  -p axiom.flush_backlog_slowdown_sets="${flush_slowdown_sets}"
  -p axiom.flush_backlog_stop_sets="${flush_stop_sets}"
  -p axiom.adaptive_memtable_bytes=0
  -p axiom.flush_threads=8
  -p axiom.flush_sort_threads="${flush_sort_threads}"
  -p axiom.compaction_threads=4
  -p axiom.merge_partitions=2
  -p axiom.k_l0="${lsm_k_l0}"
  -p axiom.k_general="${lsm_k_general}"
  -p axiom.malloc_trim_interval_ms=1000
  -p axiom.trlmap_governor_fill=0.785
  -p axiom.trlmap_governor_fpr=0.05
  -p axiom.trlmap_governor_poll_ms=100
  -p axiom.routing_sample_ms="${routing_sample_ms}"
  -p measurementtype="${measurement_type}"
  -s -load
)

{
  printf 'state=RUNNING\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'pid=%s\n' "$$"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\n' \
    "${target}" "${record_count}" "${threads}"
  printf 'memtable_shards=%s\nmemtable_bytes_per_shard=%s\nmemtable_set_bytes=%s\n' \
    "${memtable_shards}" "${memtable_bytes_per_shard}" "${memtable_set_bytes}"
  printf 'memtable_expected_entry_bytes=%s\nworkload=%s\n' \
    "${memtable_expected_entry_bytes}" "${workload}"
  printf 'adaptive_memtable_shards=%s\n' "${adaptive_memtable_shards}"
  printf 'fused_l0_promotion=%s\n' "${fused_l0_promotion}"
  printf 'coalesced_l0_flush=%s\n' "${coalesced_l0_flush}"
  printf 'lsm_k_l0=%s\nlsm_k_general=%s\n' \
    "${lsm_k_l0}" "${lsm_k_general}"
  printf 'memtable_pipeline_budget_bytes=%s\nmax_immutable_memtable_sets=%s\n' \
    "${pipeline_budget_bytes}" "${max_immutable_sets}"
  printf 'l0_max_generations=%s\n' "${l0_max_generations}"
  printf 'l0_full_speed_generations=%s\n' "${l0_full_speed_generations}"
  printf 'delayed_write_bytes_per_sec=%s\n' "${delayed_write_bps}"
  printf 'flush_backlog_slowdown_sets=%s\nflush_backlog_stop_sets=%s\n' \
    "${flush_slowdown_sets}" "${flush_stop_sets}"
  printf 'flush_sort_threads=%s\n' "${flush_sort_threads}"
  printf 'pace_compensate=%s\n' "${pace_compensate}"
  printf 'wal_fsync_ms=%s\nwal_max_bytes=%s\nwal_max_entries=%s\n' \
    "${wal_fsync_ms}" "${wal_max_bytes}" "${wal_max_entries}"
  printf 'disable_wal=%s\nalign_small_records=%s\nmeasurement_type=%s\n' \
    "${disable_wal}" "${align_small_records}" "${measurement_type}"
} > "${status}"

{
  printf 'purpose=fresh Axiom foreground and fully-settled load gate\n'
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'git_commit=%s\n' "$(git -C "${repo_root}" rev-parse HEAD)"
  printf 'binary_sha256=%s\n' "$(sha256sum "${binary}" | awk '{print $1}')"
  printf 'target=%s\nrecord_count=%s\nthreads=%s\n' \
    "${target}" "${record_count}" "${threads}"
  printf 'memtable_shards=%s\nmemtable_bytes_per_shard=%s\nmemtable_set_bytes=%s\n' \
    "${memtable_shards}" "${memtable_bytes_per_shard}" "${memtable_set_bytes}"
  printf 'memtable_expected_entry_bytes=%s\nworkload=%s\n' \
    "${memtable_expected_entry_bytes}" "${workload}"
  printf 'adaptive_memtable_shards=%s\n' "${adaptive_memtable_shards}"
  printf 'fused_l0_promotion=%s\n' "${fused_l0_promotion}"
  printf 'coalesced_l0_flush=%s\n' "${coalesced_l0_flush}"
  printf 'lsm_k_l0=%s\nlsm_k_general=%s\n' \
    "${lsm_k_l0}" "${lsm_k_general}"
  printf 'memtable_pipeline_budget_bytes=%s\nmax_immutable_memtable_sets=%s\n' \
    "${pipeline_budget_bytes}" "${max_immutable_sets}"
  printf 'l0_max_generations=%s\n' "${l0_max_generations}"
  printf 'l0_full_speed_generations=%s\n' "${l0_full_speed_generations}"
  printf 'delayed_write_bytes_per_sec=%s\n' "${delayed_write_bps}"
  printf 'flush_backlog_slowdown_sets=%s\nflush_backlog_stop_sets=%s\n' \
    "${flush_slowdown_sets}" "${flush_stop_sets}"
  printf 'flush_sort_threads=%s\n' "${flush_sort_threads}"
  printf 'pace_compensate=%s\n' "${pace_compensate}"
  printf 'wal_fsync_ms=%s\nwal_max_bytes=%s\nwal_max_entries=%s\n' \
    "${wal_fsync_ms}" "${wal_max_bytes}" "${wal_max_entries}"
  printf 'disable_wal=%s\nalign_small_records=%s\nmeasurement_type=%s\n' \
    "${disable_wal}" "${align_small_records}" "${measurement_type}"
  printf 'command='
  printf '%q ' env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
    AXIOM_PACE_COMPENSATE="${pace_compensate}" \
    AXIOM_WAL_FSYNC_MS="${wal_fsync_ms}" \
    AXIOM_TRLMAP_PARALLEL_REMOVE="${parallel_remove}" "${command[@]}"
  printf '\n'
} > "${log}"

env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  AXIOM_PACE_COMPENSATE="${pace_compensate}" \
  AXIOM_WAL_FSYNC_MS="${wal_fsync_ms}" \
  AXIOM_TRLMAP_PARALLEL_REMOVE="${parallel_remove}" \
  /usr/bin/time -v -o "${time_log}" "${command[@]}" 2>&1 |
  tee -a "${log}" |
  awk '
    /^AXIOM_CONFIG / ||
    /^\[axiom-governor-settle\] state=waiting/ ||
    / sec: [0-9]+ operations;/ ||
    /^Load (runtime|operations|throughput|cleanup)\(/ {
      print
      fflush()
    }
  '
rc=${PIPESTATUS[0]}

foreground_seconds=$(awk '/^Load runtime\(sec\):/{print $3}' "${log}" | tail -1)
cleanup_seconds=$(awk '/^Load cleanup\(sec\):/{print $3}' "${log}" | tail -1)
settled_throughput=missing
if [[ -n ${foreground_seconds} && -n ${cleanup_seconds} ]]; then
  settled_throughput=$(awk -v n="${record_count}" -v fg="${foreground_seconds}" \
    -v clean="${cleanup_seconds}" 'BEGIN { printf "%.2f", n / (fg + clean) }')
  printf 'Load settled throughput(ops/sec): %s\n' "${settled_throughput}" |
    tee -a "${log}"
fi

# Gate validation must depend only on baseline system tools.  In particular,
# do not use ripgrep here: a perfectly healthy benchmark on a fresh machine
# used to be mislabeled FAILED when `rg` was not installed.  Also retain every
# failed predicate in the status file so FAILED is always actionable.
gate=COMPLETE
gate_failures=none
add_gate_failure() {
  if [[ ${gate_failures} == none ]]; then
    gate_failures=$1
  else
    gate_failures+=",$1"
  fi
  gate=FAILED
}

if [[ ${rc} -ne 0 ]]; then
  add_gate_failure "benchmark_exit_${rc}"
fi
if ! grep -Fqx "Load operations(ops): ${record_count}" "${log}"; then
  add_gate_failure operation_count_missing_or_wrong
fi
if ! grep -Fq 'Load cleanup(sec):' "${log}"; then
  add_gate_failure cleanup_missing
fi
if ! grep -Fq 'K_FIELD_DRIFT_LEVELS=0' "${log}"; then
  add_gate_failure k_field_drift_check_missing_or_failed
fi
if ! grep -Fq '[axiom-governor-settle] state=settled' "${log}"; then
  add_gate_failure governor_settle_missing_or_failed
fi
if ! grep -Eq '^\[axiom-write-stalls\].*flushgate_ns=[0-9]+.*flushid_ns=[0-9]+' "${log}"; then
  add_gate_failure flush_stall_diagnostics_missing
fi
if ! grep -Eq '^\[axiom-cpu-foreground\] class=flush cpu_ns=[0-9]+ wall_ns=[0-9]+ spans=[0-9]+' "${log}"; then
  add_gate_failure cpu_diagnostics_missing
fi
if ! grep -Fq " flush_slowdown_sets=${flush_slowdown_sets} flush_stop_sets=${flush_stop_sets}" "${log}"; then
  add_gate_failure pressure_threshold_config_mismatch
fi
if ! grep -Fq " wal_max_bytes=${wal_max_bytes} wal_max_entries=${wal_max_entries}" "${log}"; then
  add_gate_failure wal_batch_config_mismatch
fi
if ! grep -Fq " memtable_shards=${memtable_shards} adaptive_memtable_shards=${adaptive_memtable_shards_num}" "${log}"; then
  add_gate_failure memtable_shard_config_mismatch
fi
if ! grep -Fq " fused_l0_promotion=${fused_l0_promotion_num}" "${log}"; then
  add_gate_failure fused_l0_config_mismatch
fi
if ! grep -Eq '^\[axiom-fused-l0\] promotions=[0-9]+' "${log}"; then
  add_gate_failure fused_l0_diagnostics_missing
fi
if ! grep -Fq " coalesced_l0_flush=${coalesced_l0_flush_num}" "${log}"; then
  add_gate_failure coalesced_l0_config_mismatch
fi
if ! grep -Fq " lsm_k_l0=${lsm_k_l0}" "${log}"; then
  add_gate_failure lsm_k_l0_config_mismatch
fi
if ! grep -Fq " lsm_k_general=${lsm_k_general}" "${log}"; then
  add_gate_failure lsm_k_general_config_mismatch
fi
if ! grep -Fq " l0_max_generations=${l0_max_generations}" "${log}"; then
  add_gate_failure l0_generation_config_mismatch
fi
if ! grep -Fq " l0_full_speed_generations=${l0_full_speed_generations}" "${log}"; then
  add_gate_failure l0_full_speed_generation_config_mismatch
fi
if ! grep -Eq '^\[axiom-l0-debt\] phase=settled .*peak_generations=[0-9]+' "${log}"; then
  add_gate_failure l0_debt_diagnostics_missing
fi
if ! grep -Eq '^\[axiom-coalesced-l0\] flushes=[0-9]+ input_sets=[0-9]+ max_batch=[0-9]+' "${log}"; then
  add_gate_failure coalesced_l0_diagnostics_missing
fi
if ! grep -Eq '^\[axiom-memtable-shards\] initial=[0-9]+ maximum=[0-9]+ current=[0-9]+ peak=[0-9]+ generations=[0-9]+ grows=[0-9]+ shrinks=[0-9]+' "${log}"; then
  add_gate_failure memtable_shard_diagnostics_missing
fi
if ! grep -Eq '\[axiom-routing-segpeak\].*fences_included=0' "${log}"; then
  add_gate_failure segpeak_fence_accounting_missing_or_failed
fi
grep -Eq 'FATAL|status=incomplete|READ-FAILED|INSERT-FAILED' "${log}"
failure_scan_rc=$?
if [[ ${failure_scan_rc} -eq 0 ]]; then
  add_gate_failure fatal_or_incomplete_marker_present
elif [[ ${failure_scan_rc} -gt 1 ]]; then
  add_gate_failure log_failure_scan_error
fi

{
  printf 'state=%s\n' "${gate}"
  printf 'exit=%s\n' "${rc}"
  printf 'gate_failures=%s\n' "${gate_failures}"
  printf 'finished_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'foreground_seconds=%s\n' "${foreground_seconds:-missing}"
  printf 'cleanup_seconds=%s\n' "${cleanup_seconds:-missing}"
  printf 'settled_throughput_ops_s=%s\n' "${settled_throughput}"
  printf 'memtable_shards=%s\nmemtable_bytes_per_shard=%s\nmemtable_set_bytes=%s\n' \
    "${memtable_shards}" "${memtable_bytes_per_shard}" "${memtable_set_bytes}"
  printf 'adaptive_memtable_shards=%s\n' "${adaptive_memtable_shards}"
  printf 'fused_l0_promotion=%s\n' "${fused_l0_promotion}"
  printf 'coalesced_l0_flush=%s\n' "${coalesced_l0_flush}"
  printf 'lsm_k_l0=%s\nlsm_k_general=%s\n' \
    "${lsm_k_l0}" "${lsm_k_general}"
  printf 'memtable_pipeline_budget_bytes=%s\nmax_immutable_memtable_sets=%s\n' \
    "${pipeline_budget_bytes}" "${max_immutable_sets}"
  printf 'l0_max_generations=%s\n' "${l0_max_generations}"
  printf 'l0_full_speed_generations=%s\n' "${l0_full_speed_generations}"
  printf 'delayed_write_bytes_per_sec=%s\n' "${delayed_write_bps}"
  printf 'flush_backlog_slowdown_sets=%s\nflush_backlog_stop_sets=%s\n' \
    "${flush_slowdown_sets}" "${flush_stop_sets}"
  printf 'flush_sort_threads=%s\n' "${flush_sort_threads}"
  printf 'pace_compensate=%s\n' "${pace_compensate}"
  printf 'wal_fsync_ms=%s\nwal_max_bytes=%s\nwal_max_entries=%s\n' \
    "${wal_fsync_ms}" "${wal_max_bytes}" "${wal_max_entries}"
  printf 'disable_wal=%s\nalign_small_records=%s\nmeasurement_type=%s\n' \
    "${disable_wal}" "${align_small_records}" "${measurement_type}"
  printf 'log=%s\n' "${log}"
  printf 'time_log=%s\n' "${time_log}"
} > "${status}"

printf '\n=== LOAD GATE ===\n'
grep -E \
  '^(state|exit|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s)=' \
  "${status}"

if [[ ${gate} != COMPLETE ]]; then
  exit 1
fi
