#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

# Controlled TRLMap allocator A/B/C.  This waits for the current cross-engine
# matrix before configuring or compiling anything, so neither build load nor a
# second database workload can contaminate that matrix.
prereq_status=${repo_root}/bench/results/ycsb/matrix-100m-current/matrix.status
result_dir=${repo_root}/bench/results/ycsb/allocator-ab-100m-20260817
status_file=${result_dir}/allocator-ab.status
base_workload=${ycsb_root}/workloads/axiom-workloada-96b
records=100000000
operations=100000000
threads=16

xxhash_src=${repo_root}/build/_deps/xxhash-src
abseil_src=${repo_root}/build/_deps/abseil-src
zstd_src=${repo_root}/build/_deps/zstd-src
nlohmann_src=${repo_root}/build/_deps/nlohmann_json-src

mkdir -p "${result_dir}"
if [[ -e ${status_file} ]]; then
  printf 'REFUSED: status already exists: %s\n' "${status_file}" >&2
  exit 2
fi

write_status() {
  local state=$1 variant=$2 detail=$3
  {
    printf 'state=%s\nvariant=%s\ndetail=%s\nupdated_utc=%s\n' \
      "${state}" "${variant}" "${detail}" "$(date -u +%FT%TZ)"
  } > "${status_file}"
}

write_status WAITING NONE "waiting for ${prereq_status}"
while true; do
  prereq_state=$(awk -F= '$1 == "state" {print $2; exit}' "${prereq_status}" 2>/dev/null)
  case "${prereq_state}" in
    COMPLETE) break ;;
    FAILED|REFUSED)
      write_status BLOCKED NONE "prerequisite matrix ended ${prereq_state}"
      exit 3
      ;;
  esac
  sleep 30
done

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)
ycsb_source_sha256=$(sha256sum \
  "${ycsb_root}/core/ycsbc.cc" \
  "${ycsb_root}/axiom/axiom_db.cc" | sha256sum | awk '{print $1}')

for variant in RINNE GLIBC JEMALLOC; do
  target=${repo_root}/build/ycsb-allocator-ab-100m-${variant,,}
  if [[ -e ${target} ]]; then
    write_status REFUSED "${variant}" "database path already exists: ${target}"
    exit 2
  fi
done

configure_and_build() {
  local variant=$1 malloc_entries=$2 use_jemalloc=$3
  local build_dir=${ycsb_root}/build-axiom-allocator-ab-${variant,,}-20260817
  local build_log=${result_dir}/${variant}-build.log
  write_status BUILDING "${variant}" "configure and build"
  {
    printf 'variant=%s\nrepo_commit=%s\nycsb_commit=%s\n' \
      "${variant}" "${repo_commit}" "${ycsb_commit}"
    printf 'ycsb_source_sha256=%s\n' "${ycsb_source_sha256}"
    printf 'AXIOM_TRLMAP_MALLOC_ENTRIES=%s\nAXIOM_USE_JEMALLOC=%s\n' \
      "${malloc_entries}" "${use_jemalloc}"
  } > "${build_log}"
  cmake -S "${ycsb_root}" -B "${build_dir}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBIND_AXIOM=ON \
    -DBIND_ROCKSDB=OFF \
    -DBIND_SPLINTERDB=OFF \
    -DAXIOM_TRLMAP_MALLOC_ENTRIES="${malloc_entries}" \
    -DAXIOM_USE_JEMALLOC="${use_jemalloc}" \
    -DFETCHCONTENT_SOURCE_DIR_XXHASH="${xxhash_src}" \
    -DFETCHCONTENT_SOURCE_DIR_ABSEIL="${abseil_src}" \
    -DFETCHCONTENT_SOURCE_DIR_ZSTD="${zstd_src}" \
    -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="${nlohmann_src}" \
    >> "${build_log}" 2>&1
  local rc=$?
  if [[ ${rc} -ne 0 ]]; then
    write_status FAILED "${variant}" "cmake configure rc=${rc}"
    exit "${rc}"
  fi
  cmake --build "${build_dir}" --target ycsb -j8 >> "${build_log}" 2>&1
  rc=$?
  if [[ ${rc} -ne 0 ]]; then
    write_status FAILED "${variant}" "build rc=${rc}"
    exit "${rc}"
  fi

  local binary=${build_dir}/ycsb
  {
    printf 'binary=%s\nbinary_sha256=%s\n' \
      "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')"
    ldd "${binary}"
    grep -E '^(CMAKE_BUILD_TYPE|AXIOM_TRLMAP_MALLOC_ENTRIES|AXIOM_USE_JEMALLOC):' \
      "${build_dir}/CMakeCache.txt"
  } >> "${build_log}"
}

monitor_pid() {
  local variant=$1 pid=$2 target=$3 output=$4
  while kill -0 "${pid}" 2>/dev/null; do
    local rss anon file vms pss_anon pss_file private_clean private_dirty
    local lazyfree anonhuge dbk readb writeb memavail dirty writeback
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
    vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null)
    pss_anon=$(awk '/^Pss_Anon:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    pss_file=$(awk '/^Pss_File:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    private_clean=$(awk '/^Private_Clean:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    private_dirty=$(awk '/^Private_Dirty:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    lazyfree=$(awk '/^LazyFree:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    anonhuge=$(awk '/^AnonHugePages:/ {print $2}' "/proc/${pid}/smaps_rollup" 2>/dev/null)
    readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null)
    writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null)
    dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
    memavail=$(awk '/^MemAvailable:/ {print $2}' /proc/meminfo)
    dirty=$(awk '/^Dirty:/ {print $2}' /proc/meminfo)
    writeback=$(awk '/^Writeback:/ {print $2}' /proc/meminfo)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$(date -u +%FT%TZ)" "${variant}" "${pid}" "${rss:-0}" "${anon:-0}" \
      "${file:-0}" "${vms:-0}" "${pss_anon:-0}" "${pss_file:-0}" \
      "${private_clean:-0}" "${private_dirty:-0}" "${lazyfree:-0}" \
      "${anonhuge:-0}" "${dbk:-0}" "${readb:-0}" "${writeb:-0}" \
      "${memavail:-0}" "${dirty:-0}" "${writeback:-0}" >> "${output}"
    sleep 10
  done
}

run_one() {
  local variant=$1
  local build_dir=${ycsb_root}/build-axiom-allocator-ab-${variant,,}-20260817
  local binary=${build_dir}/ycsb
  local target=${repo_root}/build/ycsb-allocator-ab-100m-${variant,,}
  local log=${result_dir}/${variant}.log
  local resource=${result_dir}/${variant}-resources.tsv
  local -a allocator_env=()
  if [[ ${variant} == JEMALLOC ]]; then
    # stats_print is observational and emits jemalloc's final mapped/retained
    # ledger at process exit; it does not select non-default decay tuning.
    allocator_env=(MALLOC_CONF=stats_print:true)
  fi

  write_status RUNNING "${variant}" "100M load + 100M YCSB A operations"
  printf 'utc\tvariant\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tpss_anon_kib\tpss_file_kib\tprivate_clean_kib\tprivate_dirty_kib\tlazyfree_kib\tanonhuge_kib\tdb_kib\tread_bytes\twrite_bytes\tsys_memavailable_kib\tsys_dirty_kib\tsys_writeback_kib\n' > "${resource}"
  {
    printf 'variant=%s\nrepo_commit=%s\nycsb_commit=%s\nycsb_source_sha256=%s\n' \
      "${variant}" "${repo_commit}" "${ycsb_commit}" "${ycsb_source_sha256}"
    printf 'binary=%s\nbinary_sha256=%s\ntarget=%s\n' \
      "${binary}" "$(sha256sum "${binary}" | awk '{print $1}')" "${target}"
    printf 'records=%s operations=%s threads=%s started_utc=%s\n' \
      "${records}" "${operations}" "${threads}" "$(date -u +%FT%TZ)"
    printf 'command=env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_CMPRD_MAX=1 AXIOM_CMPRD_FG_COMPLETIONS=64 '
    printf '%q ' "${allocator_env[@]}" "${binary}" -db axiom -threads "${threads}" \
      -P "${base_workload}" -p recordcount="${records}" \
      -p operationcount="${operations}" -p axiom.dbpath="${target}" \
      -p axiom.disable_wal=false -p axiom.memtable_shards=8 \
      -p axiom.memtable_bytes=50331648 -p axiom.memtable_pipeline_budget_bytes=536870912 \
      -p axiom.memtable_expected_entry_bytes=96 \
      -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
      -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
      -p axiom.merge_partitions=2 -p axiom.k=8 \
      -p axiom.malloc_trim_interval_ms=1000 \
      -p axiom.trlmap_governor_fill=0.785 \
      -p axiom.trlmap_governor_fpr=0.05 \
      -p axiom.trlmap_governor_poll_ms=100 \
      -p axiom.routing_sample_ms=1000 -load -run
    printf '\n'
  } > "${log}"

  env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_CMPRD_MAX=1 \
    AXIOM_CMPRD_FG_COMPLETIONS=64 "${allocator_env[@]}" \
    "${binary}" -db axiom -threads "${threads}" -P "${base_workload}" \
    -p recordcount="${records}" -p operationcount="${operations}" \
    -p axiom.dbpath="${target}" -p axiom.disable_wal=false \
    -p axiom.memtable_shards=8 -p axiom.memtable_bytes=50331648 \
    -p axiom.memtable_pipeline_budget_bytes=536870912 \
    -p axiom.memtable_expected_entry_bytes=96 \
    -p axiom.max_immutable_memtable_sets=1 -p axiom.adaptive_memtable_bytes=0 \
    -p axiom.flush_threads=8 -p axiom.compaction_threads=4 \
    -p axiom.merge_partitions=2 -p axiom.k=8 \
    -p axiom.malloc_trim_interval_ms=1000 \
    -p axiom.trlmap_governor_fill=0.785 \
    -p axiom.trlmap_governor_fpr=0.05 \
    -p axiom.trlmap_governor_poll_ms=100 \
    -p axiom.routing_sample_ms=1000 -load -run >> "${log}" 2>&1 &
  local pid=$!
  monitor_pid "${variant}" "${pid}" "${target}" "${resource}"
  wait "${pid}"
  local rc=$?
  {
    printf 'phase_exit=%s finished_utc=%s\n' "${rc}" "$(date -u +%FT%TZ)"
    du -sh "${target}" 2>/dev/null || true
    awk -F '\t' 'NR > 1 {
      if ($4 > max_rss) max_rss=$4;
      if ($5 > max_anon) max_anon=$5;
      if ($8 > max_pss_anon) max_pss_anon=$8;
      if ($11 > max_private_dirty) max_private_dirty=$11
    } END {
      printf "resource_peaks rss_kib=%d rss_anon_kib=%d pss_anon_kib=%d private_dirty_kib=%d\n",
             max_rss, max_anon, max_pss_anon, max_private_dirty
    }' "${resource}"
  } >> "${log}"
  if [[ ${rc} -ne 0 ]]; then
    write_status FAILED "${variant}" "benchmark rc=${rc}"
    exit "${rc}"
  fi
}

configure_and_build RINNE OFF OFF
configure_and_build GLIBC ON OFF
configure_and_build JEMALLOC ON ON

run_one RINNE
run_one GLIBC
run_one JEMALLOC

write_status COMPLETE ALL "all allocator arms complete; databases retained"
exit 0
