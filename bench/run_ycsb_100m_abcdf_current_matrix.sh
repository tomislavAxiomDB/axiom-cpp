#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp

result_dir=${repo_root}/bench/results/ycsb/matrix-100m-current
base_workload=${ycsb_root}/workloads/axiom-workloada-96b
status_file=${result_dir}/matrix.status
records=100000000
operations=100000000
run_version=v2

axiom_db_prefix=${repo_root}/build/ycsb-current-axiom-100m
rocks_db_prefix=${repo_root}/build/ycsb-current-rocks-100m
splinter_db_prefix=${repo_root}/build/ycsb-current-splinter-100m

mkdir -p "${result_dir}"
if [[ -e ${status_file} ]]; then
  printf 'REFUSED: status already exists: %s\n' "${status_file}" >&2
  exit 2
fi
for prefix in "${axiom_db_prefix}" "${rocks_db_prefix}" "${splinter_db_prefix}"; do
  for workload in A B C D F; do
    path=${prefix}-${workload}-${run_version}
    [[ ${prefix} == "${splinter_db_prefix}" ]] && path=${path}.db
    if [[ -e ${path} ]]; then
      printf 'state=REFUSED\nexisting_path=%s\n' "${path}" > "${status_file}"
      exit 2
    fi
  done
done

repo_commit=$(git -C "${repo_root}" rev-parse HEAD)
ycsb_commit=$(git -C "${ycsb_root}" rev-parse HEAD)
ycsb_source_sha256=$(sha256sum \
  "${ycsb_root}/core/ycsbc.cc" \
  "${ycsb_root}/axiom/axiom_db.cc" \
  "${ycsb_root}/rocksdb/rocksdb_db.cc" \
  "${ycsb_root}/splinterdb/splinterdb_db.cc" | sha256sum | awk '{print $1}')

write_status() {
  local state=$1 engine=$2 workload=$3
  {
    printf 'state=%s\nengine=%s\nworkload=%s\nupdated_utc=%s\n' \
      "${state}" "${engine}" "${workload}" "$(date -u +%FT%TZ)"
    printf 'repo_commit=%s\nycsb_commit=%s\nycsb_source_sha256=%s\n' \
      "${repo_commit}" "${ycsb_commit}" "${ycsb_source_sha256}"
  } > "${status_file}"
}

monitor_pid() {
  local pid=$1 target=$2 phase=$3 output=$4
  while kill -0 "${pid}" 2>/dev/null; do
    local rss anon file vms dbk avail readb writeb
    rss=$(awk '/^VmRSS:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    anon=$(awk '/^RssAnon:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    file=$(awk '/^RssFile:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    vms=$(awk '/^VmSize:/ {print $2}' "/proc/${pid}/status" 2>/dev/null || printf 0)
    readb=$(awk '/^read_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    writeb=$(awk '/^write_bytes:/ {print $2}' "/proc/${pid}/io" 2>/dev/null || printf 0)
    dbk=$(du -sk "${target}" 2>/dev/null | awk '{print $1}')
    avail=$(df -B1 --output=avail /root | tail -n 1 | tr -d ' ')
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$(date -u +%FT%TZ)" "${phase}" "${pid}" "${rss:-0}" "${anon:-0}" \
      "${file:-0}" "${vms:-0}" "${dbk:-0}" "${readb:-0}" "${writeb:-0}" \
      "${avail:-0}" >> "${output}"
    sleep 10
  done
}

run_one() {
  local engine=$1 workload=$2 target=$3 resource=$4 log=$5
  shift 5
  write_status RUNNING "${engine}" "${workload}"
  {
    printf '\n=== engine=%s workload=%s started_utc=%s ===\n' \
      "${engine}" "${workload}" "$(date -u +%FT%TZ)"
    printf 'records=%s operations=%s repo_commit=%s ycsb_commit=%s ycsb_source_sha256=%s\n' \
      "${records}" "${operations}" "${repo_commit}" "${ycsb_commit}" \
      "${ycsb_source_sha256}"
    printf 'target=%s\ncommand=' "${target}"
    printf '%q ' "$@"
    printf '\n'
  } >> "${log}"
  "$@" >> "${log}" 2>&1 &
  local pid=$!
  monitor_pid "${pid}" "${target}" "${workload}" "${resource}"
  wait "${pid}"
  local rc=$?
  printf 'phase_exit=%s finished_utc=%s\n' "${rc}" "$(date -u +%FT%TZ)" >> "${log}"
  if [[ ${rc} -ne 0 ]]; then
    write_status FAILED "${engine}" "${workload}"
    exit "${rc}"
  fi
}

run_engine() {
  local engine=$1 threads=$2 target_prefix=$3 ycsb=$4 dbname=$5
  local axiom_memtable_set_bytes=402653184
  local axiom_memtable_bytes_per_shard=$((axiom_memtable_set_bytes / threads))
  local log=${result_dir}/${engine}.log
  local resource=${result_dir}/${engine}-resources.tsv
  printf 'utc\tphase\tpid\trss_kib\trss_anon_kib\trss_file_kib\tvmsize_kib\tdb_kib\tread_bytes\twrite_bytes\tfs_avail_bytes\n' > "${resource}"
  : > "${log}"
  printf 'engine=%s threads=%s binary_sha256=%s\n' \
    "${engine}" "${threads}" "$(sha256sum "${ycsb}" | awk '{print $1}')" >> "${log}"

  local workload read update rmw insert dist
  while read -r workload read update rmw insert dist; do
    local target=${target_prefix}-${workload}-${run_version}
    [[ ${engine} == SPLINTER ]] && target=${target}.db
    local -a engine_args
    case "${engine}" in
      AXIOM)
        engine_args=(-p axiom.dbpath="${target}" -p axiom.disable_wal=false
          -p axiom.memtable_shards="${threads}"
          -p axiom.memtable_bytes="${axiom_memtable_bytes_per_shard}"
          -p axiom.memtable_pipeline_budget_bytes=536870912
          -p axiom.memtable_expected_entry_bytes=96
          -p axiom.max_immutable_memtable_sets=1
          -p axiom.adaptive_memtable_bytes=0 -p axiom.flush_threads=8
          -p axiom.compaction_threads=4 -p axiom.merge_partitions=2 -p axiom.k=8
          -p axiom.malloc_trim_interval_ms=1000
          -p axiom.trlmap_governor_fill=0.785
          -p axiom.trlmap_governor_fpr=0.05
          -p axiom.trlmap_governor_poll_ms=100
          -p axiom.routing_sample_ms=1000)
        ;;
      ROCKS)
        engine_args=(-p rocksdb.dbname="${target}" -p rocksdb.destroy=false
          -p rocksdb.preset=meta_direct_nocache)
        ;;
      SPLINTER)
        engine_args=(-p splinterdb.dbpath="${target}" -p splinterdb.direct=true
          -p splinterdb.use_log=true -p splinterdb.cache_mb=1024
          -p splinterdb.checkpoint_mb=1024 -p splinterdb.disk_gb=64
          -p splinterdb.page_kb=4 -p splinterdb.extent_kb=128
          -p splinterdb.memtable_mb=24 -p splinterdb.fanout=8
          -p splinterdb.io_qd=256 -p splinterdb.filter_hash_bits=26)
        ;;
    esac
    local -a command=("${ycsb}" -db "${dbname}" -threads "${threads}"
      -P "${base_workload}" "${engine_args[@]}" -p operationcount="${operations}"
      -p readproportion="${read}" -p updateproportion="${update}"
      -p readmodifywriteproportion="${rmw}" -p insertproportion="${insert}"
      -p scanproportion=0 -p requestdistribution="${dist}" -load -run)
    if [[ ${engine} == AXIOM ]]; then
      run_one "${engine}" "${workload}" "${target}" "${resource}" "${log}" \
        env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_CMPRD_MAX=1 \
        AXIOM_CMPRD_FG_COMPLETIONS=64 "${command[@]}"
    else
      run_one "${engine}" "${workload}" "${target}" "${resource}" "${log}" \
        "${command[@]}"
    fi
    printf 'arm_database_size workload=%s: ' "${workload}" >> "${log}"
    du -sh "${target}" >> "${log}" 2>/dev/null || true
    rm -rf -- "${target}"
  done <<'EOF'
A 0.50 0.50 0.00 0.00 zipfian
B 0.95 0.05 0.00 0.00 zipfian
C 1.00 0.00 0.00 0.00 zipfian
D 0.95 0.00 0.00 0.05 latest
F 0.50 0.00 0.50 0.00 zipfian
EOF

  printf '\nengine_complete_utc=%s\n' "$(date -u +%FT%TZ)" >> "${log}"
}

write_status RUNNING AXIOM A
run_engine AXIOM 16 "${axiom_db_prefix}" "${ycsb_root}/build-axiom/ycsb" axiom

write_status RUNNING ROCKS A
run_engine ROCKS 16 "${rocks_db_prefix}" "${ycsb_root}/build-rocks/ycsb" rocksdb

write_status RUNNING SPLINTER A
run_engine SPLINTER 8 "${splinter_db_prefix}" "${ycsb_root}/build-splinter/ycsb" splinterdb

write_status COMPLETE ALL ALL
exit 0
