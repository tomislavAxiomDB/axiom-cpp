#!/usr/bin/env bash
# Local-only qualification; never prepares a raw device or launches YCSB.
set -Eeuo pipefail
export LC_ALL=C TZ=UTC
if [[ $# != 2 && $# != 3 ]]; then
    printf 'usage: bash %s BUILD_DIR LOCAL_DEPENDENCY_CACHE_DIR [JOBS=16]\n' "$0" >&2
    exit 2
fi
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
build_dir=$1
deps=$(realpath -e -- "$2")
jobs=${3:-16}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 2
for dependency in abseil-src nlohmann_json-src xxhash-src zstd-src; do
    [[ -d $deps/$dependency ]] || { printf 'Missing local dependency: %s\n' "$deps/$dependency" >&2; exit 1; }
done
cmake -S "$repo/third_party/YCSB-cpp" -B "$build_dir" \
    -DBIND_AXIOM=ON -DBUILD_TESTING=ON -DAXIOM_ROOT="$repo" \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DFETCHCONTENT_UPDATES_DISCONNECTED=ON \
    -DFETCHCONTENT_SOURCE_DIR_ABSEIL="$deps/abseil-src" \
    -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON="$deps/nlohmann_json-src" \
    -DFETCHCONTENT_SOURCE_DIR_XXHASH="$deps/xxhash-src" \
    -DFETCHCONTENT_SOURCE_DIR_ZSTD="$deps/zstd-src"
cmake --build "$build_dir" --parallel "$jobs" --target \
    ycsb \
    test_database_pool \
    test_flush_pipeline \
    test_trl_wide_retirement \
    test_trl_frontier_multiplicity \
    test_trl_widen_batch_routes \
    test_trl_lazy_widen \
    test_trl_empty_level_birth \
    test_trl_value_visibility \
    test_trl_flush_packed \
    test_trl_flush_lazy_batch \
    test_trl_memory_accounting \
    test_trl_min_known_bits \
    test_trl_route_projection \
    test_trl_governor_freeze \
    test_trl_memory_geometry \
    test_geometric_deepening \
    test_wal_serialization \
    test_wal_write_pipeline \
    test_wal_async_sync \
    test_compaction_reader_lifetime \
    test_bottom_epoch_crash_recovery \
    test_compaction_route_pipeline \
    test_published_sort_cycles \
    test_streaming_route_admission \
    test_streaming_route_journal \
    test_streaming_route_batch_reader \
    test_coalesced_publication \
    test_published_route_sort \
    test_packed_route_bits \
    test_packed_route_insert \
    test_packed_route_stream \
    test_trl_inplace_insert \
    test_trl_packed_retire \
    test_memtable_budget \
    test_rinne_donor_convoy \
    test_rinne_scan_slot_reuse \
    test_rinne_memory_stats \
    test_handle_table_dense_reuse \
    bench_published_route_sort \
    bench_trl_inplace_work \
    bench_trl_retire_work
selection='^(database_pool|database_pool_small_cache|flush_pipeline|flush_pipeline_restart|trl_wide_retirement|trl_frontier_multiplicity|trl_widen_batch_routes|trl_lazy_widen|trl_empty_level_birth|trl_value_visibility|trl_flush_packed|trl_flush_lazy_batch|trl_memory_accounting|trl_min_known_bits|trl_route_projection|trl_governor_freeze|trl_memory_geometry|geometric_deepening|wal_serialization|wal_serialization_pool|wal_write_pipeline|wal_async_sync|wal_async_sync_pool|compaction_reader_lifetime|bottom_epoch_crash_recovery|streaming_route_crash_recovery|streaming_route_finish_crash_recovery|compaction_route_pipeline|published_sort_cycles|streaming_route_admission|streaming_route_journal|streaming_route_batch_reader|coalesced_publication|published_route_sort|packed_route_bits|packed_route_insert|packed_route_stream|trl_inplace_insert|trl_packed_retire|trl_packed_retire_no_shrink|memtable_budget|rinne_donor_convoy|rinne_scan_slot_reuse|rinne_memory_stats|handle_table_dense_reuse)$'
count=$(ctest --test-dir "$build_dir/axiom-build" -N -R "$selection" | awk '/Total Tests:/ {print $NF}')
[[ $count == 45 ]] || { printf 'Expected 45 selected tests, found %s\n' "$count" >&2; exit 1; }
ctest --test-dir "$build_dir/axiom-build" -R "$selection" --timeout 180 --output-on-failure
bash "$repo/bench/run_axiom_raw_nvme_5b_a_route_cpu.sh" --self-test
