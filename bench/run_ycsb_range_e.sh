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
export TZ=UTC

repo_root=${RANGE_E_REPO_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}

tag=${RANGE_E_TAG:-range-e}
records=${RANGE_E_RECORDS:-100000000}
operations=${RANGE_E_OPS:-10000000}
threads=${RANGE_E_THREADS:-96}
phases=${RANGE_E_PHASES:-"load run"}
# YCSB core workload letter. E is the historical default of this launcher; the
# others use the standard core proportions and request distributions.
#   A read .50 update .50 zipfian     B read .95 update .05 zipfian
#   C read 1.0 zipfian                D read .95 insert .05 latest
#   E scan .95 insert .05 zipfian     F read .50 rmw .50 zipfian
wl=${RANGE_E_WORKLOAD_LETTER:-E}
case ${wl} in
  A) p_read=0.50; p_update=0.50; p_rmw=0; p_scan=0; p_insert=0; dist=zipfian ;;
  B) p_read=0.95; p_update=0.05; p_rmw=0; p_scan=0; p_insert=0; dist=zipfian ;;
  C) p_read=1.0;  p_update=0;    p_rmw=0; p_scan=0; p_insert=0; dist=zipfian ;;
  D) p_read=0.95; p_update=0;    p_rmw=0; p_scan=0; p_insert=0.05; dist=latest ;;
  E) p_read=0;    p_update=0;    p_rmw=0; p_scan=${RANGE_E_SCAN_PROPORTION:-0.95}; p_insert=${RANGE_E_INSERT_PROPORTION:-0.05}; dist=zipfian ;;
  F) p_read=0.50; p_update=0;    p_rmw=0.50; p_scan=0; p_insert=0; dist=zipfian ;;
  *) printf 'invalid RANGE_E_WORKLOAD_LETTER: %s\n' "${wl}" >&2; exit 2 ;;
esac
scan_proportion=${p_scan}
insert_proportion=${p_insert}
# Optional override of the workload's request distribution (zipfian|uniform|latest),
# e.g. to separate hot-page cache hits from structural read cost.
dist=${RANGE_E_DIST:-${dist}}
# Reuse an already-loaded database directory (the `db` dir of a previous run of
# the same engine) for a run-only phase: no pre-write, engine opens existing.
reuse_db=${RANGE_E_REUSE_DB:-}
min_scan=${RANGE_E_MIN_SCAN:-1}
max_scan=${RANGE_E_MAX_SCAN:-100}
db_root=${RANGE_E_DB_ROOT:-/mnt/nvme1}
engine=${RANGE_E_ENGINE:-axiom}   # axiom | rocks | splinter
case ${engine} in axiom|rocks|splinter) ;; *) printf 'invalid engine: %s\n' "${engine}" >&2; exit 2 ;; esac
if [[ ${engine} == rocks ]]; then
  ycsb=${RANGE_E_YCSB:-${repo_root}/third_party/YCSB-cpp/build-rocks/ycsb}
elif [[ ${engine} == splinter ]]; then
  ycsb=${RANGE_E_YCSB:-${repo_root}/third_party/YCSB-cpp/build-splinter/ycsb}
else
  ycsb=${RANGE_E_YCSB:-${repo_root}/third_party/YCSB-cpp/build-axiom/ycsb}
fi
# RocksDB gets the matrix script's best-known load treatment (16 load threads,
# 4 KiB aligned blocks, 16 background jobs, 4 subcompactions); run threads match.
rocks_load_threads=${RANGE_E_ROCKS_LOAD_THREADS:-16}
# SplinterDB registers every thread that touches the handle against a
# compile-time MAX_THREADS of 64, shared with its background workers, the
# main thread and YCSB's status thread. 96 client threads cannot fit, so the
# splinter engine clamps the client count; background workers are sized to
# leave headroom under the cap. Cache is its buffer pool (all reads go through
# it) and is set to the RSS the other engines showed at 100M.
splinter_threads=${RANGE_E_SPLINTER_THREADS:-48}
splinter_cache_mb=${RANGE_E_SPLINTER_CACHE_MB:-1024}
splinter_disk_gb=${RANGE_E_SPLINTER_DISK_GB:-96}
# splinterdb.h: ~1 memtable bg thread per 10 inserting threads, 1-2 normal bg
# threads per inserting thread; all count against MAX_THREADS=64.
splinter_memtable_bg=${RANGE_E_SPLINTER_MEMTABLE_BG:-2}
splinter_normal_bg=${RANGE_E_SPLINTER_NORMAL_BG:-6}
# Range iterators read ahead >= 2 extents (256 KB) per compacted branch; the
# first 100M E arm read 640 KB per 50-record scan. false disables scan
# read-ahead only (compaction read-ahead keeps prefetch_kb / default).
splinter_scan_prefetch=${RANGE_E_SPLINTER_SCAN_PREFETCH:-true}
splinter_prewrite=${RANGE_E_SPLINTER_PREWRITE:-true}
# Axiom page cache budget in MiB (0 = off, the engine default). A comparison
# instrument for memory-parity arms against engines that cache data.
axiom_page_cache_mb=${RANGE_E_AXIOM_PAGE_CACHE_MB:-0}
# Axiom idle fold: merge resting tiers after this many ms without write activity
# (0 = off, the engine default).
axiom_fold_idle_ms=${RANGE_E_AXIOM_FOLD_IDLE_MS:-0}
if [[ ${engine} == splinter ]]; then threads=${splinter_threads}; fi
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
  # A 1B store is ~150 GB (Axiom) to 256 GB (SplinterDB pre-written); a load
  # that runs out of space dies mid-WAL-sync (2026-09-06, 3.5 TB disk full of
  # earlier stores). Refuse rather than start a run that cannot finish.
  min_free_gb=${RANGE_E_MIN_FREE_GB:-400}
  free_gb=$(df -BG --output=avail "${db_root}" | tail -1 | tr -dc '0-9')
  if (( free_gb < min_free_gb )); then
    printf 'refusing to launch: %s has %s GB free, need %s GB (RANGE_E_MIN_FREE_GB)\n' "${db_root}" "${free_gb}" "${min_free_gb}" >&2
    exit 2
  fi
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
  # Bash may read the remainder of its source after the benchmark finishes.
  # Run an immutable per-launch copy so subsequent harness edits cannot corrupt
  # the running shell's parser position or its final status publication.
  cp -- "${BASH_SOURCE[0]}" "${result_dir}/runner.sh"
  {
    printf 'state=SUBMITTING\nunit=%s.service\nresult_dir=%s\nsubmitted_utc=%s\n' \
      "${unit}" "${result_dir}" "$(now_utc)"
  } > "${result_dir}/tracked-service.status"
  {
    printf 'tag=%s\nengine=%s\nrecords=%s\noperations=%s\nthreads=%s\nphases=%s\n' \
      "${tag}" "${engine}" "${records}" "${operations}" "${threads}" "${phases}"
    printf 'scan_proportion=%s\ninsert_proportion=%s\nmin_scan=%s\nmax_scan=%s\n' \
      "${scan_proportion}" "${insert_proportion}" "${min_scan}" "${max_scan}"
    printf 'workload_letter=%s\nreuse_db=%s\nrequest_distribution=%s\naxiom_page_cache_mb=%s\naxiom_fold_idle_ms=%s\n' "${wl}" "${reuse_db}" "${dist}" "${axiom_page_cache_mb}" "${axiom_fold_idle_ms}"
    printf 'ycsb=%s\nycsb_sha256=%s\n' "${ycsb}" "$(sha256sum "${ycsb}" | awk '{print $1}')"
    printf 'repo_commit=%s\nrepo_dirty_sha256=%s\n' \
      "$(git -C "${repo_root}" rev-parse HEAD 2>/dev/null || echo unknown)" \
      "$(git -C "${repo_root}" diff 2>/dev/null | sha256sum | awk '{print $1}')"
    printf 'extra_props=%s\nextra_env=%s\nfiocal_dev_file=%s\n' \
      "${extra_props}" "${extra_env}" "${fiocal_dev_file}"
    printf 'splinter_threads=%s\nsplinter_cache_mb=%s\nsplinter_memtable_bg=%s\nsplinter_normal_bg=%s\nsplinter_scan_prefetch=%s\n' \
      "${splinter_threads}" "${splinter_cache_mb}" "${splinter_memtable_bg}" "${splinter_normal_bg}" "${splinter_scan_prefetch}"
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
    --setenv=RANGE_E_REPO_ROOT="${repo_root}" \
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
    --setenv=RANGE_E_SPLINTER_THREADS="${splinter_threads}" \
    --setenv=RANGE_E_SPLINTER_CACHE_MB="${splinter_cache_mb}" \
    --setenv=RANGE_E_SPLINTER_DISK_GB="${splinter_disk_gb}" \
    --setenv=RANGE_E_SPLINTER_MEMTABLE_BG="${splinter_memtable_bg}" \
    --setenv=RANGE_E_SPLINTER_NORMAL_BG="${splinter_normal_bg}" \
    --setenv=RANGE_E_SPLINTER_SCAN_PREFETCH="${splinter_scan_prefetch}" \
    --setenv=RANGE_E_SPLINTER_PREWRITE="${splinter_prewrite}" \
    --setenv=RANGE_E_AXIOM_PAGE_CACHE_MB="${axiom_page_cache_mb}" \
    --setenv=RANGE_E_AXIOM_FOLD_IDLE_MS="${axiom_fold_idle_ms}" \
    --setenv=RANGE_E_WORKLOAD_LETTER="${wl}" --setenv=RANGE_E_DIST="${dist}" \
    --setenv=RANGE_E_REUSE_DB="${reuse_db}" \
    --setenv=RANGE_E_PROFILE_ROOT="${RANGE_E_PROFILE_ROOT:-}" \
    --setenv=RANGE_E_PROFILE_MODE="${RANGE_E_PROFILE_MODE:-full}" \
    --setenv=RANGE_E_PROFILE_INTERVAL_MS="${RANGE_E_PROFILE_INTERVAL_MS:-0}" \
    --setenv=RANGE_E_PROFILE_DEVICE="${RANGE_E_PROFILE_DEVICE:-nvme1n1}" \
    "${result_dir}/runner.sh"
  printf '[range-e-tracked] unit=%s.service result_dir=%s status=%s/tracked-service.status\n' \
    "${unit}" "${result_dir}" "${result_dir}"
  exit 0
fi

# ---- inside the service (or RANGE_E_FOREGROUND=true by hand) ----
[[ -n ${result_dir} ]] || { result_dir=${db_root}/axiom-${tag}.$(date -u +%Y%m%dT%H%M%SZ); mkdir -p "${result_dir}"; }
status=${result_dir}/tracked-service.status
db=${result_dir}/db
if [[ -n ${reuse_db} ]]; then
  [[ -d ${reuse_db} ]] || { printf 'reuse_db missing: %s\n' "${reuse_db}" >&2; exit 2; }
  db=${reuse_db}
fi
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

# Every report carries a UTC timestamp; never align independent tools by row.
TZ=UTC S_TIME_FORMAT=ISO iostat -y -t -x -d -m 1 > "${result_dir}/iostat.log" 2>&1 &
iostat_pid=$!

db_binding=axiom; load_threads=${threads}
if [[ ${engine} == rocks ]]; then db_binding=rocksdb; load_threads=${rocks_load_threads}; fi
if [[ ${engine} == splinter ]]; then
  db_binding=splinterdb; threads=${splinter_threads}; load_threads=${splinter_threads}
  mkdir -p "${db}"
  # SplinterDB fallocates only its first 128 KiB extent and grows the file by
  # extending O_DIRECT writes. On XFS every extending write takes the inode
  # lock exclusively, and 20 inserting threads spent most samples in
  # xfs_ilock (2026-09-04). MEASURED, 10M x 128 B, 20 threads: as-is 165K/s,
  # fallocated 325K/s, fully pre-written 4.6M/s. Pre-write the whole file so
  # the engine's writes are plain overwrites of allocated, written extents.
  if [[ -z ${reuse_db} && ${splinter_prewrite} == true && ! -e ${db}/splinter.db ]]; then
    prewrite_start=$(date +%s.%N)
    dd if=/dev/zero of="${db}/splinter.db" bs=1M count=$((splinter_disk_gb * 1024)) \
      oflag=direct status=none
    printf 'splinter_prewrite_gb=%s\nsplinter_prewrite_seconds=%.1f\n' \
      "${splinter_disk_gb}" "$(echo "$(date +%s.%N) - ${prewrite_start}" | bc -l)" \
      >> "${result_dir}/tracked-service.status"
  fi
fi
common=(
  "${ycsb}" -db "${db_binding}" -threads "${threads}" -P "${workload}"
  -p loadthreadcount="${load_threads}" -p runthreadcount="${threads}"
  -p recordcount="${records}" -p operationcount="${operations}"
  -p readproportion="${p_read}" -p updateproportion="${p_update}"
  -p readmodifywriteproportion="${p_rmw}"
  -p scanproportion="${scan_proportion}" -p insertproportion="${insert_proportion}"
  -p requestdistribution="${dist}"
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
  -p axiom.page_cache_bytes=$(( axiom_page_cache_mb * 1048576 ))
  -p axiom.fold_idle_ms="${axiom_fold_idle_ms}"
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
splinter_props=(
  -p splinterdb.dbpath="${db}/splinter.db"
  -p splinterdb.direct=true -p splinterdb.use_log=true
  -p splinterdb.cache_mb="${splinter_cache_mb}" -p splinterdb.checkpoint_mb=1024
  -p splinterdb.disk_gb="${splinter_disk_gb}"
  -p splinterdb.page_kb=4 -p splinterdb.extent_kb=128
  -p splinterdb.memtable_mb=24 -p splinterdb.fanout=8
  -p splinterdb.io_qd=256 -p splinterdb.filter_hash_bits=26
  -p splinterdb.memtable_bg="${splinter_memtable_bg}" -p splinterdb.normal_bg="${splinter_normal_bg}"
  -p splinterdb.scan_prefetch="${splinter_scan_prefetch}"
  -p splinterdb.open_existing="$([[ -n ${reuse_db} ]] && echo true || echo false)"
)
if [[ ${engine} == rocks ]]; then
  command=(
    env "${extra_environment[@]}"
    "${common[@]}" "${rocks_props[@]}" "${extra[@]}" ${load_flag} ${run_flag}
  )
elif [[ ${engine} == splinter ]]; then
  command=(
    env "${extra_environment[@]}"
    "${common[@]}" "${splinter_props[@]}" "${extra[@]}" ${load_flag} ${run_flag}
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
profile_pid=""
if [[ -n ${ycsb_pid} ]]; then
  "${repo_root}/bench/sample_process_rss.sh" "${ycsb_pid}" \
    "${result_dir}/fast-rss-samples.tsv" 250 "${result_dir}/fast-rss-peak" \
    > "${result_dir}/rss-sampler.log" 2>&1 &
  rss_pid=$!
  if [[ ${engine} == axiom && -n ${RANGE_E_PROFILE_ROOT:-} ]]; then
    if [[ /proc/${ycsb_pid}/exe -ef ${ycsb} ]]; then
      profile_dir=$(mktemp -d "${RANGE_E_PROFILE_ROOT%/}/axiom-${tag}.XXXXXXXX")
      printf 'profile_dir=%s\n' "${profile_dir}" >> "${status}"
      bash "${repo_root}/bench/profile_axiom_process.sh" "${ycsb_pid}" "${profile_dir}" \
        49 "${RANGE_E_PROFILE_MODE:-full}" \
        > "${result_dir}/profile-launcher.log" 2>&1 &
      profile_pid=$!
    else
      printf 'profile refused: PID does not match the configured binary\n' >&2
      printf 'profile_refused=binary-mismatch\n' >> "${status}"
    fi
  fi
fi
set +e
wait "${ycsb_wrapper_pid}"; exit_code=$?
set -e
kill "${iostat_pid}" 2>/dev/null || true; wait "${iostat_pid}" 2>/dev/null || true
[[ -n ${rss_pid} ]] && { kill "${rss_pid}" 2>/dev/null || true; wait "${rss_pid}" 2>/dev/null || true; }
if [[ -n ${profile_pid} ]]; then
  profile_exit=0
  wait "${profile_pid}" || profile_exit=$?
  printf 'profile_exit=%s\n' "${profile_exit}" >> "${status}"
fi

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
