#!/usr/bin/env bash
# Small correctness qualification, NOT a 2B performance comparison. The caller
# must explicitly create/format an empty pool first; this script never formats,
# trims, deletes a store, changes mounts, or touches unrelated benchmark queues.
set -euo pipefail
if [[ $# != 5 ]]; then
    echo 'Usage: bash bench/qualify_storage_pool.sh YCSB_BINARY file|raw BACKING LOGICAL_ROOT NEW_LOG_DIR' >&2
    exit 2
fi
binary=$(realpath "$1")
backend=$2
backing=$(realpath "$3")
logical_root=$4
log_dir=$5
case "$backend" in file|raw) ;; *) echo 'backend must be file or raw' >&2; exit 2 ;; esac
mkdir "$log_dir" # refuse to replace old results
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
export MALLOC_ARENA_MAX=16 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_PACE_COMPENSATE=1
export AXIOM_WAL_FSYNC_MS=5 AXIOM_TRLMAP_PARALLEL_REMOVE=1 AXIOM_IO_SCHED_MODE=off
export AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_DEFER_COVERED=1
export AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1
export AXIOM_ROUTE_INNER_PARALLEL=1 AXIOM_ROUTE_STREAMING=1 AXIOM_FUSE_UPPER_COHORTS=0
export AXIOM_EXACT_COHORT_CARRY=1 AXIOM_SCAN_MERGE_ADMISSION=1 AXIOM_PRETERMINAL_FOLD=1
common=(-db axiom -threads 96 -P "$repo/tests/storage_pool_ycsb.properties"
        -p "axiom.storage_backend=$backend" -p "axiom.storage_path=$backing"
        -p "axiom.dbpath=$logical_root")
check_log() {
    local log=$1 count=$2
    grep -Fx "Run operations(ops): $count" "$log" >/dev/null
    grep -F '[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0' "$log" >/dev/null
    if grep -E '(not_found|get_error|decode_error|scan_errors|db_errors|decode_errors)=[1-9][0-9]*|FATAL:|\[(INSERT|READ|UPDATE|SCAN|READMODIFYWRITE|DELETE)-FAILED: Count=[1-9][0-9]*' "$log"; then
        echo "FAIL: error counter in $log" >&2; exit 1
    fi
}
echo 'Loading 10M keys and checking every key (normal 608 MiB pipeline, 5% FPR governor).'
"$binary" "${common[@]}" -load -run > "$log_dir/load-and-read.log" 2>&1
grep -Fx 'Load operations(ops): 10000000' "$log_dir/load-and-read.log" >/dev/null
check_log "$log_dir/load-and-read.log" 10000000
echo 'Reopening and checking every key again.'
"$binary" "${common[@]}" -run > "$log_dir/reopen-read.log" 2>&1
check_log "$log_dir/reopen-read.log" 10000000
echo 'Reopening for 200K range scans of 1–100 records.'
"$binary" "${common[@]}" -p requestdistribution=uniform -p operationcount=200000 \
    -p readproportion=0 -p scanproportion=1 -p minscanlength=1 -p maxscanlength=100 \
    -p scanlengthdistribution=uniform -run > "$log_dir/scans.log" 2>&1
check_log "$log_dir/scans.log" 200000
grep -F '[axiom-scan] phase=foreground scans=200000 ' "$log_dir/scans.log" >/dev/null
echo "PASS storage qualification; logs=$log_dir (synthetic pool retained)"
