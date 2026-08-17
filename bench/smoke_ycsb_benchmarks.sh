#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
workload=${ycsb_root}/workloads/axiom-workloada-96b
records=${YCSB_SMOKE_RECORDS:-1000}
operations=${YCSB_SMOKE_OPERATIONS:-1000}
scratch=$(mktemp -d "${TMPDIR:-/tmp}/axiom-ycsb-smoke.XXXXXXXX")

cleanup() {
  rm -rf -- "${scratch}"
}
trap cleanup EXIT

validate_log() {
  local engine=$1 log=$2
  if ! grep -qx "Load operations(ops): ${records}" "${log}" ||
     ! grep -qx "Run operations(ops): ${operations}" "${log}" ||
     ! grep -q '^Run cleanup(sec): ' "${log}" ||
     grep -Eq 'READ-FAILED|FATAL|Caught exception|status=(IOError|Corruption)' "${log}"; then
    printf '%s smoke validation failed; retained log follows:\n' "${engine}" >&2
    sed -n '1,240p' "${log}" >&2
    exit 1
  fi
  printf '%-8s PASS  load=%s run=%s\n' "${engine}" "${records}" "${operations}"
}

for binary in \
  "${ycsb_root}/build-axiom/ycsb" \
  "${ycsb_root}/build-rocks/ycsb" \
  "${ycsb_root}/build-splinter/ycsb"; do
  if [[ ! -x ${binary} ]]; then
    printf 'missing benchmark binary: %s\nrun bench/build_ycsb_benchmarks.sh first\n' \
      "${binary}" >&2
    exit 2
  fi
done

axiom_log=${scratch}/axiom.log
env MALLOC_ARENA_MAX=2 AXIOM_TRLMAP_LAZY_SEGS=1 \
  "${ycsb_root}/build-axiom/ycsb" \
  -db axiom -threads 2 -P "${workload}" \
  -p recordcount="${records}" -p operationcount="${operations}" \
  -p axiom.dbpath="${scratch}/axiom" \
  -p axiom.disable_wal=false -p axiom.size_tiered=true \
  -p axiom.memtable_shards=2 -p axiom.memtable_bytes=1048576 \
  -p axiom.memtable_pipeline_budget_bytes=8388608 \
  -p axiom.max_immutable_memtable_sets=1 \
  -p axiom.flush_threads=2 -p axiom.compaction_threads=1 \
  -p axiom.merge_partitions=1 -p axiom.k=8 \
  -load -run >"${axiom_log}" 2>&1
validate_log axiom "${axiom_log}"

rocks_log=${scratch}/rocks.log
"${ycsb_root}/build-rocks/ycsb" \
  -db rocksdb -threads 2 -P "${workload}" \
  -p recordcount="${records}" -p operationcount="${operations}" \
  -p rocksdb.dbname="${scratch}/rocks" \
  -p rocksdb.destroy=false -p rocksdb.preset=meta_direct_nocache \
  -p rocksdb.wait_for_compact_on_cleanup=true \
  -load -run >"${rocks_log}" 2>&1
validate_log rocks "${rocks_log}"

splinter_log=${scratch}/splinter.log
"${ycsb_root}/build-splinter/ycsb" \
  -db splinterdb -threads 2 -P "${workload}" \
  -p recordcount="${records}" -p operationcount="${operations}" \
  -p splinterdb.dbpath="${scratch}/splinter.db" \
  -p splinterdb.direct=true -p splinterdb.use_log=true \
  -p splinterdb.cache_mb=64 -p splinterdb.checkpoint_mb=64 \
  -p splinterdb.disk_gb=2 -p splinterdb.page_kb=4 \
  -p splinterdb.extent_kb=128 -p splinterdb.memtable_mb=24 \
  -p splinterdb.fanout=8 -p splinterdb.io_qd=64 \
  -p splinterdb.filter_hash_bits=26 \
  -load -run >"${splinter_log}" 2>&1
validate_log splinter "${splinter_log}"

printf 'All vendored YCSB engine smoke tests passed.\n'
