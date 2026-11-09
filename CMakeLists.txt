cmake_minimum_required(VERSION 3.10)
project(axiom-cpp)

# CMake 4 removed old policy compatibility. zstd 1.5.5 still declares
# a 2.8 minimum even though its build explicitly selects policies from 3.13.
# Raise the compatibility floor inherited by fetched subprojects without
# changing Axiom's own policy set on older CMake releases.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.0)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Set default build type to Release if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Compiler flags for all builds
# Warning flags
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wshadow")
# Additional warning flags for safety
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wformat=2 -Wcast-qual -Wstrict-aliasing=2")
# Catch uninitialized variables at compile time
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wuninitialized -Wmaybe-uninitialized")

# Debug build flags
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -O0 -fno-omit-frame-pointer")
# Enable sanitizers for debug builds (optional, can be disabled if needed)
# set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -fsanitize=address -fsanitize=undefined -fsanitize=leak")
# Enable debug mode for libstdc++ (optional, can be disabled if needed)
# set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -D_GLIBCXX_DEBUG")

# Release build flags
# set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG -fno-omit-frame-pointer")
# Release code generation target. "native" tunes for the build machine (performance and
# benchmark builds). Binaries that must run on other x86-64 machines use a portable level,
# e.g. -DAXIOM_MARCH=x86-64-v2 (ci/run_suite.py --mode portable).
set(AXIOM_MARCH "native" CACHE STRING "Release -march= target: native, or a portable level such as x86-64-v2")
set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG -fno-omit-frame-pointer -g -march=${AXIOM_MARCH}")
# set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG -fno-omit-frame-pointer -g -march=native -fsanitize=address")
# set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG -fno-omit-frame-pointer -mno-avx512f -mno-avx512vl -mno-avx512bw -mno-avx512dq -mno-avx")

# Fetch xxhash (header-only)
include(FetchContent)
FetchContent_Declare(
    xxhash
    GIT_REPOSITORY https://github.com/Cyan4973/xxHash.git
    GIT_TAG v0.8.2
)
FetchContent_MakeAvailable(xxhash)

# Fetch Abseil for B-tree
FetchContent_Declare(
    abseil
    GIT_REPOSITORY https://github.com/abseil/abseil-cpp.git
    GIT_TAG 20240116.2
)
set(ABSL_PROPAGATE_CXX_STD ON)
FetchContent_MakeAvailable(abseil)

# Fetch zstd for compression
FetchContent_Declare(
    zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.5
)
FetchContent_MakeAvailable(zstd)
if(NOT TARGET libzstd_static)
    add_subdirectory(${zstd_SOURCE_DIR}/build/cmake ${zstd_BINARY_DIR})
endif()

# nlohmann/json (header-only)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)
FetchContent_MakeAvailable(nlohmann_json)

# Rinne v14 pool allocator (vendored, built as a static lib target)
add_subdirectory(lib/rinne)

# Core library: benchmark adapters and other embedders must exercise the exact
# same implementation as the CLI, rather than maintaining copied source lists.
add_library(axiom_core STATIC
    src/storage_io.cpp
    src/trl_map.cpp
    src/trl_segment_io.cpp
    src/varint.cpp
    src/memtable.cpp
    src/flush.cpp
    src/parallel_flush.cpp
    src/flush_range_writer.cpp
    src/flush_sort_executor.cpp
    src/compaction_executor.cpp
    src/compaction_read_pipeline.cpp
    src/compaction_route_pipeline.cpp
    src/sorted_run_reader.cpp
    src/record_page.cpp
    src/database.cpp
    src/db.cpp
    src/encoding.cpp
    src/sst_file_writer.cpp
    src/column_family_registry.cpp
    src/database_write_batch.cpp
    src/database_wal.cpp
    src/database_ingest.cpp
    src/checkpoint.cpp
    src/database_identity.cpp
    src/backup.cpp
    src/options_file.cpp
    src/db_options.cpp
    src/rolling_tiers.cpp
    src/database_scan.cpp
    src/database_cache.cpp
    src/database_size.cpp
    src/wal.cpp
    src/wal_frame.cpp
    src/wal_flush_coverage.cpp
    src/write_batch.cpp
    src/range_tombstone_codec.cpp
    src/dump_metadata.cpp
    src/bucket_metadata.cpp
    src/run_generation.cpp
    src/heap_accounting.cpp
    src/compaction.cpp
    src/bucket_id_allocator.cpp
    src/file_number_allocator.cpp
    src/physical_run_lifetime.cpp
    src/process_memory.cpp
    src/statistics.cpp
    src/logger.cpp
)

# Add source files
add_executable(axiom-cpp
    src/main.cpp
    tests/test_shift_bits.cpp
    tests/test_trlmap_serialize.cpp
    tests/test_absl_btree_mem.cpp
)

add_executable(axiom-memory-report
    tools/process_memory_report.cpp
)
target_link_libraries(axiom-memory-report PRIVATE axiom_core)

# Include directories
target_include_directories(axiom_core PUBLIC
    include
    src
    ${xxhash_SOURCE_DIR}
    ${zstd_SOURCE_DIR}/lib
)

# Optional jemalloc (malloc/free replacement; good for realloc-heavy workloads). Link first so symbols resolve here.
option(AXIOM_USE_JEMALLOC "Link jemalloc as the malloc implementation" OFF)
if(AXIOM_USE_JEMALLOC)
    find_library(JEMALLOC_LIBRARY NAMES jemalloc)
    if(NOT JEMALLOC_LIBRARY)
        message(FATAL_ERROR
            "AXIOM_USE_JEMALLOC is ON but libjemalloc was not found. "
            "Install libjemalloc-dev (e.g. apt install libjemalloc-dev) or configure with -DAXIOM_USE_JEMALLOC=OFF")
    endif()
endif()

# liburcu-memb: RCU-published TRLMap layout snapshots (lock-free readers)
find_library(URCU_MEMB_LIBRARY NAMES urcu-memb)
if(NOT URCU_MEMB_LIBRARY)
    message(FATAL_ERROR
        "liburcu-memb not found. Install liburcu-dev (e.g. apt install liburcu-dev).")
endif()

# liburing: per-thread ring for foreground page reads (include/uring_read.h).
# The ring is runtime-gated by AXIOM_URING_READ; linking it is unconditional so
# one binary serves both arms of an A/B.
find_library(URING_LIBRARY NAMES uring)
if(NOT URING_LIBRARY)
    message(FATAL_ERROR
        "liburing not found. Install liburing-dev (e.g. apt install liburing-dev).")
endif()

# Link Abseil, zstd, nlohmann_json
if(AXIOM_USE_JEMALLOC)
    target_link_libraries(axiom_core PUBLIC ${JEMALLOC_LIBRARY})
endif()
target_link_libraries(axiom_core PUBLIC absl::btree absl::flat_hash_map absl::base libzstd_static nlohmann_json::nlohmann_json)
target_link_libraries(axiom_core PUBLIC rinne_rt ${URCU_MEMB_LIBRARY} ${URING_LIBRARY})
target_link_libraries(axiom-cpp PRIVATE axiom_core)

add_executable(axiom-storage tools/storage_admin.cpp)
target_link_libraries(axiom-storage PRIVATE axiom_core)
add_executable(axiom-tool tools/axiom_tool.cpp)
target_link_libraries(axiom-tool PRIVATE axiom_core)

# Optional use through its own API; no hooks are added to ordinary KV operations.
add_library(axiom_relational STATIC src/relational.cpp src/relational_codec.cpp)
target_link_libraries(axiom_relational PUBLIC axiom_core)

add_executable(test_semantic_storage EXCLUDE_FROM_ALL bench/tests/test_semantic_storage.cpp)
target_link_libraries(test_semantic_storage PRIVATE axiom_core)

# Embedded C ABI; the engine's established compilation/configuration is shared.
add_library(axiom_c STATIC src/c_api.cpp)
target_link_libraries(axiom_c PUBLIC axiom_core)
add_library(axiom_rocksdb_c STATIC src/rocksdb_c.cpp)
target_include_directories(axiom_rocksdb_c PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include/compat)
target_link_libraries(axiom_rocksdb_c PUBLIC axiom_core)

option(AXIOM_BUILD_RELATIONAL_COMPARISON "Build native relational comparison driver (requires libpq)" OFF)
if(AXIOM_BUILD_RELATIONAL_COMPARISON)
    find_path(AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR libpq-fe.h PATH_SUFFIXES postgresql)
    find_library(AXIOM_RELATIONAL_POSTGRES_LIBRARY pq)
    if(NOT AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR OR NOT AXIOM_RELATIONAL_POSTGRES_LIBRARY)
        message(FATAL_ERROR "The relational comparison driver requires libpq headers and library")
    endif()
    add_executable(order_comparison bench/relational/order_comparison.cpp)
    target_include_directories(order_comparison PRIVATE ${AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR})
    target_link_libraries(order_comparison PRIVATE axiom_relational ${AXIOM_RELATIONAL_POSTGRES_LIBRARY})
    include(bench/relational/myrocks.cmake)
    include(bench/relational/sqlite.cmake)
endif()

# Explicit raw-device diagnostic for the adaptive admission curve. Excluded
# from normal builds; invoke the target when validating scheduler changes.
add_executable(bench_io_scheduler_direct_probe EXCLUDE_FROM_ALL
    bench/io_scheduler_direct_probe.cpp
)
target_link_libraries(bench_io_scheduler_direct_probe PRIVATE axiom_core)

# Read-only postmortem scanner for a YCSB output bucket. Excluded from normal
# builds because it generates and sorts the exact expected logical-key cohort.
add_executable(audit_ycsb_bucket EXCLUDE_FROM_ALL
    bench/audit_ycsb_bucket.cpp
)
target_link_libraries(audit_ycsb_bucket PRIVATE axiom_core)

# Compare directly searchable fence candidates against the exact retained
# legacy bytes in a real database. Excluded from normal builds.
add_executable(audit_fence_formats EXCLUDE_FROM_ALL
    bench/audit_fence_formats.cpp
)
target_link_libraries(audit_fence_formats PRIVATE axiom_core)

include(CTest)
option(AXIOM_BUILD_FUZZERS "Build focused Clang/libFuzzer parser tests" OFF)
if(AXIOM_BUILD_FUZZERS)
    add_subdirectory(tests/fuzz)
endif()
option(AXIOM_BUILD_SERVER "Build the authenticated single-node gRPC daemon" OFF)
if(AXIOM_BUILD_SERVER)
    add_subdirectory(server)
endif()
if(BUILD_TESTING)
    add_executable(test_wal_read_buffer tests/test_wal_read_buffer.cpp)
    target_link_libraries(test_wal_read_buffer PRIVATE axiom_core)
    add_test(NAME wal_read_buffer COMMAND test_wal_read_buffer)
    set_tests_properties(wal_read_buffer PROPERTIES TIMEOUT 30)
    add_executable(test_varint_bounds tests/test_varint_bounds.cpp)
    target_link_libraries(test_varint_bounds PRIVATE axiom_core)
    add_test(NAME varint_bounds COMMAND test_varint_bounds)
    set_tests_properties(varint_bounds PROPERTIES TIMEOUT 30)
    add_executable(test_logger tests/test_logger.cpp)
    target_link_libraries(test_logger PRIVATE axiom_core)
    target_link_options(test_logger PRIVATE "-Wl,--wrap=write" "-Wl,--wrap=writev" "-Wl,--wrap=fdatasync")
    add_test(NAME logger COMMAND test_logger)
    set_tests_properties(logger PROPERTIES TIMEOUT 120)
    add_executable(test_ingest_concurrency tests/test_ingest_concurrency.cpp)
    target_link_libraries(test_ingest_concurrency PRIVATE axiom_core)
    add_test(NAME ingest_concurrency COMMAND test_ingest_concurrency)
    set_tests_properties(ingest_concurrency PROPERTIES TIMEOUT 180)
    add_executable(test_ingest_copy tests/test_ingest_copy.cpp)
    target_link_libraries(test_ingest_copy PRIVATE axiom_core)
    target_link_options(test_ingest_copy PRIVATE "-Wl,--wrap=read")
    add_test(NAME ingest_copy COMMAND test_ingest_copy)
    set_tests_properties(ingest_copy PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_executable(test_ingest_empty_compaction tests/test_ingest_empty_compaction.cpp)
    target_link_libraries(test_ingest_empty_compaction PRIVATE axiom_core)
    add_test(NAME ingest_empty_compaction COMMAND test_ingest_empty_compaction)
    set_tests_properties(ingest_empty_compaction PROPERTIES TIMEOUT 180)
    add_executable(test_ingest_flush_barrier tests/test_ingest_flush_barrier.cpp)
    target_link_libraries(test_ingest_flush_barrier PRIVATE axiom_core)
    target_link_options(test_ingest_flush_barrier PRIVATE "-Wl,--wrap=fsync")
    add_test(NAME ingest_flush_barrier COMMAND test_ingest_flush_barrier)
    set_tests_properties(ingest_flush_barrier PROPERTIES TIMEOUT 180)
    add_executable(test_ingest_cohort_closure tests/test_ingest_cohort_closure.cpp)
    target_link_libraries(test_ingest_cohort_closure PRIVATE axiom_core)
    add_test(NAME ingest_cohort_closure COMMAND test_ingest_cohort_closure)
    set_tests_properties(ingest_cohort_closure PROPERTIES TIMEOUT 180)
    add_executable(test_uring_unavailable tests/test_uring_unavailable.cpp)
    target_link_libraries(test_uring_unavailable PRIVATE axiom_core)
    add_test(NAME uring_unavailable COMMAND test_uring_unavailable)
    set_tests_properties(uring_unavailable PROPERTIES TIMEOUT 300)
    add_executable(test_uring_partial_submit tests/test_uring_partial_submit.cpp)
    target_link_libraries(test_uring_partial_submit PRIVATE axiom_core)
    target_link_options(test_uring_partial_submit PRIVATE "-Wl,--wrap=io_uring_submit"
        "-Wl,--wrap=io_uring_submit_and_wait" "-Wl,--wrap=io_uring_queue_init" "-Wl,--wrap=io_uring_queue_exit")
    add_test(NAME uring_partial_submit COMMAND test_uring_partial_submit)
    add_test(NAME uring_partial_submit_sqpoll COMMAND test_uring_partial_submit --sqpoll)
    set_tests_properties(uring_partial_submit uring_partial_submit_sqpoll PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_executable(test_uring_completion_identity tests/test_uring_completion_identity.cpp)
    target_link_libraries(test_uring_completion_identity PRIVATE axiom_core)
    target_link_options(test_uring_completion_identity PRIVATE "-Wl,--wrap=io_uring_submit"
        "-Wl,--wrap=io_uring_submit_and_wait" "-Wl,--wrap=io_uring_queue_exit"
        "-Wl,--wrap=_ZN5axiom7storage8IsPoolFdEi"
        "-Wl,--wrap=_ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE")
    add_test(NAME uring_completion_identity COMMAND test_uring_completion_identity)
    set_tests_properties(uring_completion_identity PROPERTIES TIMEOUT 120)
    add_executable(test_uring_completion_retry tests/test_uring_completion_retry.cpp)
    target_link_libraries(test_uring_completion_retry PRIVATE axiom_core)
    target_link_options(test_uring_completion_retry PRIVATE "-Wl,--wrap=io_uring_submit"
        "-Wl,--wrap=io_uring_submit_and_wait" "-Wl,--wrap=__io_uring_get_cqe" "-Wl,--wrap=io_uring_queue_exit")
    add_test(NAME uring_completion_retry COMMAND test_uring_completion_retry)
    add_test(NAME uring_completion_retry_sqpoll COMMAND test_uring_completion_retry --sqpoll)
    set_tests_properties(uring_completion_retry uring_completion_retry_sqpoll PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_executable(test_compaction_read_failure tests/test_compaction_read_failure.cpp)
    target_link_libraries(test_compaction_read_failure PRIVATE axiom_core)
    target_link_options(test_compaction_read_failure PRIVATE "-Wl,--wrap=io_uring_submit"
        "-Wl,--wrap=__io_uring_get_cqe" "-Wl,--wrap=poll" "-Wl,--wrap=io_uring_queue_exit")
    add_test(NAME compaction_read_failure COMMAND test_compaction_read_failure)
    set_tests_properties(compaction_read_failure PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77)
    add_executable(test_compaction_error_boundary tests/test_compaction_error_boundary.cpp)
    target_link_libraries(test_compaction_error_boundary PRIVATE axiom_core)
    target_link_options(test_compaction_error_boundary PRIVATE "-Wl,--wrap=read" "-Wl,--wrap=write")
    add_test(NAME compaction_error_boundary COMMAND test_compaction_error_boundary)
    set_tests_properties(compaction_error_boundary PROPERTIES TIMEOUT 180)
    add_executable(test_layout_publication_failure tests/test_layout_publication_failure.cpp)
    target_link_libraries(test_layout_publication_failure PRIVATE axiom_core)
    target_link_options(test_layout_publication_failure PRIVATE
        "-Wl,--wrap=open"
        "-Wl,--wrap=write"
        "-Wl,--wrap=read"
        "-Wl,--wrap=fsync"
        "-Wl,--wrap=close"
        "-Wl,--wrap=ftruncate"
        "-Wl,--wrap=rename"
        "-Wl,--wrap=_Znwm"
        "-Wl,--wrap=_ZN5axiom6TRLMap8AddLevelERKNS0_11LevelConfigE")
    add_test(NAME layout_publication_failure COMMAND test_layout_publication_failure)
    set_tests_properties(layout_publication_failure PROPERTIES TIMEOUT 180)
    add_executable(test_layout_corruption tests/test_layout_corruption.cpp)
    target_link_libraries(test_layout_corruption PRIVATE axiom_core)
    add_test(NAME layout_corruption COMMAND test_layout_corruption)
    set_tests_properties(layout_corruption PROPERTIES TIMEOUT 45)
    add_executable(test_get_record_corruption tests/test_get_record_corruption.cpp)
    target_link_libraries(test_get_record_corruption PRIVATE axiom_core)
    target_link_options(test_get_record_corruption PRIVATE "-Wl,--wrap=pread")
    add_test(NAME get_record_corruption COMMAND test_get_record_corruption)
    set_tests_properties(get_record_corruption PROPERTIES TIMEOUT 60)
    add_executable(test_io_pressure_lifetime tests/test_io_pressure_lifetime.cpp)
    target_link_libraries(test_io_pressure_lifetime PRIVATE axiom_core)
    add_test(NAME io_pressure_lifetime COMMAND test_io_pressure_lifetime)
    set_tests_properties(io_pressure_lifetime PROPERTIES TIMEOUT 45)
    add_executable(test_pressure_io_gate_handoff tests/test_pressure_io_gate_handoff.cpp)
    target_link_libraries(test_pressure_io_gate_handoff PRIVATE axiom_core)
    add_test(NAME pressure_io_gate_handoff COMMAND test_pressure_io_gate_handoff)
    set_tests_properties(pressure_io_gate_handoff PROPERTIES TIMEOUT 30)
    add_executable(test_background_error tests/test_background_error.cpp)
    target_link_libraries(test_background_error PRIVATE axiom_c)
    target_link_options(test_background_error PRIVATE "-Wl,--wrap=pwrite" "-Wl,--wrap=write")
    add_test(NAME background_error COMMAND test_background_error)
    set_tests_properties(background_error PROPERTIES TIMEOUT 90)
    add_executable(test_background_admission tests/test_background_admission.cpp)
    target_link_libraries(test_background_admission PRIVATE axiom_core)
    add_test(NAME background_admission COMMAND test_background_admission)
    set_tests_properties(background_admission PROPERTIES TIMEOUT 60)
    add_executable(test_background_family_admission tests/test_background_family_admission.cpp)
    target_link_libraries(test_background_family_admission PRIVATE axiom_core)
    target_link_options(test_background_family_admission PRIVATE "-Wl,--wrap=write" "-Wl,--wrap=pwrite")
    add_test(NAME background_family_admission COMMAND test_background_family_admission)
    set_tests_properties(background_family_admission PROPERTIES TIMEOUT 120)
    add_executable(test_first_transaction_barrier tests/test_first_transaction_barrier.cpp)
    target_link_libraries(test_first_transaction_barrier PRIVATE axiom_core)
    target_link_options(test_first_transaction_barrier PRIVATE "-Wl,--wrap=write" "-Wl,--wrap=pwrite")
    add_test(NAME first_transaction_barrier COMMAND test_first_transaction_barrier)
    set_tests_properties(first_transaction_barrier PROPERTIES TIMEOUT 120)
    add_executable(test_trl_segment_failure tests/test_trl_segment_failure.cpp)
    target_link_libraries(test_trl_segment_failure PRIVATE axiom_core)
    target_link_options(test_trl_segment_failure PRIVATE "-Wl,--wrap=ZSTD_compressBound"
        "-Wl,--wrap=ZSTD_compress" "-Wl,--wrap=write" "-Wl,--wrap=pwrite"
        "-Wl,--wrap=fsync" "-Wl,--wrap=close")
    add_test(NAME trl_segment_failure COMMAND test_trl_segment_failure)
    set_tests_properties(trl_segment_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_remove_failure tests/test_trl_remove_failure.cpp)
    target_link_libraries(test_trl_remove_failure PRIVATE axiom_core ${CMAKE_DL_LIBS})
    target_link_options(test_trl_remove_failure PRIVATE "-Wl,--wrap=_Znwm"
        "-Wl,--wrap=rinne_pin_and_translate_v14" "-Wl,--wrap=rinne_release_v14")
    add_test(NAME trl_remove_failure COMMAND test_trl_remove_failure)
    set_tests_properties(trl_remove_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_dense_remove_failure tests/test_trl_dense_remove_failure.cpp)
    target_link_libraries(test_trl_dense_remove_failure PRIVATE axiom_core)
    target_link_options(test_trl_dense_remove_failure PRIVATE "-Wl,--wrap=_Znwm"
        "-Wl,--wrap=rinne_pin_and_translate_v14" "-Wl,--wrap=rinne_release_v14"
        "-Wl,--wrap=rinne_hrealloc")
    add_test(NAME trl_dense_remove_failure COMMAND test_trl_dense_remove_failure)
    set_tests_properties(trl_dense_remove_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_source_retirement_failure tests/test_trl_source_retirement_failure.cpp)
    target_link_libraries(test_trl_source_retirement_failure PRIVATE axiom_core)
    target_link_options(test_trl_source_retirement_failure PRIVATE
        "-Wl,--wrap=_ZN5axiom6TRLMap32RetirePublishedRouteSourceDomainERNS0_30PublishedSourceRetirementEpochEjmmm")
    add_test(NAME trl_source_retirement_failure COMMAND test_trl_source_retirement_failure)
    set_tests_properties(trl_source_retirement_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_fused_allocation_failure tests/test_trl_fused_allocation_failure.cpp)
    target_link_libraries(test_trl_fused_allocation_failure PRIVATE axiom_core)
    target_link_options(test_trl_fused_allocation_failure PRIVATE
        "-Wl,--wrap=pthread_rwlock_rdlock" "-Wl,--wrap=pthread_rwlock_unlock"
        "-Wl,--wrap=rinne_halloc" "-Wl,--wrap=rinne_pin_and_translate_v14"
        "-Wl,--wrap=rinne_release_v14"
        "-Wl,--wrap=_ZN5axiom6TRLMap37RelocatePublishedHashBatchWidthFrozenEPmPhmmtRKSt6vectorItSaItEEibjb")
    add_test(NAME trl_fused_allocation_failure COMMAND test_trl_fused_allocation_failure)
    set_tests_properties(trl_fused_allocation_failure PROPERTIES TIMEOUT 180)
    add_executable(test_compaction_read_tokens tests/test_compaction_read_tokens.cpp)
    target_link_libraries(test_compaction_read_tokens PRIVATE axiom_core)
    target_link_options(test_compaction_read_tokens PRIVATE "-Wl,--wrap=_Znwm")
    add_test(NAME compaction_read_tokens COMMAND test_compaction_read_tokens)
    set_tests_properties(compaction_read_tokens PROPERTIES TIMEOUT 90)
    add_executable(test_compaction_read_completions tests/test_compaction_read_completions.cpp)
    target_link_libraries(test_compaction_read_completions PRIVATE axiom_core ${CMAKE_DL_LIBS})
    target_link_options(test_compaction_read_completions PRIVATE "-Wl,--wrap=io_uring_submit"
        "-Wl,--wrap=_ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE"
        "-Wl,--export-dynamic-symbol=pthread_join")
    add_test(NAME compaction_read_completions COMMAND test_compaction_read_completions)
    set_tests_properties(compaction_read_completions PROPERTIES TIMEOUT 90)
    add_executable(test_trl_rela_failure tests/test_trl_rela_failure.cpp)
    target_link_libraries(test_trl_rela_failure PRIVATE axiom_core)
    target_link_options(test_trl_rela_failure PRIVATE "-Wl,--wrap=rinne_halloc"
        "-Wl,--wrap=rinne_pin_and_translate_v14" "-Wl,--wrap=rinne_release_v14"
        "-Wl,--wrap=_Znwm" "-Wl,--wrap=munmap")
    add_test(NAME trl_rela_failure COMMAND test_trl_rela_failure)
    set_tests_properties(trl_rela_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_eager_widen_failure tests/test_trl_eager_widen_failure.cpp)
    target_link_libraries(test_trl_eager_widen_failure PRIVATE axiom_core)
    target_link_options(test_trl_eager_widen_failure PRIVATE
        "-Wl,--wrap=rinne_halloc" "-Wl,--wrap=rinne_hfree"
        "-Wl,--wrap=rinne_pin_and_translate_v14" "-Wl,--wrap=rinne_release_v14")
    add_test(NAME trl_eager_widen_failure COMMAND test_trl_eager_widen_failure)
    set_tests_properties(trl_eager_widen_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_retirement_allocation_failure tests/test_trl_retirement_allocation_failure.cpp)
    target_link_libraries(test_trl_retirement_allocation_failure PRIVATE axiom_core)
    target_link_options(test_trl_retirement_allocation_failure PRIVATE "-Wl,--wrap=_Znwm"
        "-Wl,--wrap=munmap" "-Wl,--wrap=urcu_memb_synchronize_rcu"
        "-Wl,--wrap=rinne_pin_and_translate_v14" "-Wl,--wrap=rinne_release_v14")
    add_test(NAME trl_retirement_allocation_failure COMMAND test_trl_retirement_allocation_failure)
    set_tests_properties(trl_retirement_allocation_failure PROPERTIES TIMEOUT 120)
    add_executable(test_trl_staging_mmap_failure tests/test_trl_staging_mmap_failure.cpp)
    target_link_libraries(test_trl_staging_mmap_failure PRIVATE axiom_core)
    target_link_options(test_trl_staging_mmap_failure PRIVATE "-Wl,--wrap=mmap"
        "-Wl,--wrap=munmap" "-Wl,--wrap=rinne_pin_and_translate_v14"
        "-Wl,--wrap=rinne_release_v14")
    add_test(NAME trl_staging_mmap_failure COMMAND test_trl_staging_mmap_failure)
    set_tests_properties(trl_staging_mmap_failure PROPERTIES TIMEOUT 120)
    add_executable(test_metadata_incarnation_failure tests/test_metadata_incarnation_failure.cpp)
    target_link_libraries(test_metadata_incarnation_failure PRIVATE axiom_core)
    add_test(NAME metadata_incarnation_failure COMMAND test_metadata_incarnation_failure)
    set_tests_properties(metadata_incarnation_failure PROPERTIES TIMEOUT 120)
    add_executable(test_invariant_policy tests/test_invariant_policy.cpp)
    target_link_libraries(test_invariant_policy PRIVATE axiom_core)
    target_link_options(test_invariant_policy PRIVATE "-Wl,--wrap=pread")
    add_test(NAME invariant_policy COMMAND test_invariant_policy)
    set_tests_properties(invariant_policy PROPERTIES TIMEOUT 90)
    add_executable(test_trl_read_failure tests/test_trl_read_failure.cpp)
    target_link_libraries(test_trl_read_failure PRIVATE axiom_core)
    target_link_options(test_trl_read_failure PRIVATE "-Wl,--wrap=rinne_pin_and_translate_v14"
        "-Wl,--wrap=rinne_release_v14")
    add_test(NAME trl_read_failure COMMAND test_trl_read_failure)
    set_tests_properties(trl_read_failure PROPERTIES TIMEOUT 60)
    add_executable(test_trl_read_candidates tests/test_trl_read_candidates.cpp)
    target_link_libraries(test_trl_read_candidates PRIVATE axiom_core)
    add_test(NAME trl_read_candidates COMMAND test_trl_read_candidates)
    set_tests_properties(trl_read_candidates PROPERTIES TIMEOUT 60)
    add_executable(test_trl_insert_failure tests/test_trl_insert_failure.cpp)
    target_link_libraries(test_trl_insert_failure PRIVATE axiom_core ${CMAKE_DL_LIBS})
    target_link_options(test_trl_insert_failure PRIVATE "-Wl,--wrap=rinne_halloc"
        "-Wl,--wrap=rinne_hrealloc" "-Wl,--wrap=rinne_pin_and_translate_v14"
        "-Wl,--wrap=rinne_release_v14" "-Wl,--export-dynamic-symbol=pthread_create")
    add_test(NAME trl_insert_failure COMMAND test_trl_insert_failure)
    set_tests_properties(trl_insert_failure PROPERTIES TIMEOUT 120)
    add_executable(test_database_start_failure tests/test_database_start_failure.cpp)
    target_link_libraries(test_database_start_failure PRIVATE axiom_core ${CMAKE_DL_LIBS})
    target_link_options(test_database_start_failure PRIVATE "-Wl,--wrap=pread"
        "-Wl,--wrap=mmap" "-Wl,--wrap=munmap" "-Wl,--wrap=_Znwm"
        "-Wl,--export-dynamic-symbol=pthread_create" "-Wl,--export-dynamic-symbol=pthread_join")
    add_test(NAME database_start_failure COMMAND test_database_start_failure)
    set_tests_properties(database_start_failure PROPERTIES TIMEOUT 180)
    add_executable(test_database_result_error tests/test_database_result_error.cpp)
    target_link_libraries(test_database_result_error PRIVATE axiom_core)
    target_link_options(test_database_result_error PRIVATE "-Wl,--wrap=malloc")
    add_test(NAME database_result_error COMMAND test_database_result_error)
    set_tests_properties(database_result_error PROPERTIES TIMEOUT 90)
    add_executable(test_wal_failure_drain tests/test_wal_failure_drain.cpp)
    target_link_libraries(test_wal_failure_drain PRIVATE axiom_core)
    target_link_options(test_wal_failure_drain PRIVATE "-Wl,--wrap=write"
        "-Wl,--wrap=pwrite" "-Wl,--wrap=close")
    add_test(NAME wal_failure_drain COMMAND test_wal_failure_drain)
    set_tests_properties(wal_failure_drain PROPERTIES TIMEOUT 120)
    add_executable(test_wal_rotation_path_failure tests/test_wal_rotation_path_failure.cpp)
    target_link_libraries(test_wal_rotation_path_failure PRIVATE axiom_core)
    add_test(NAME wal_rotation_path_failure COMMAND test_wal_rotation_path_failure)
    set_tests_properties(wal_rotation_path_failure PROPERTIES TIMEOUT 90)
    add_executable(test_rocksdb_c tests/test_rocksdb_c.c)
    set_target_properties(test_rocksdb_c PROPERTIES LINKER_LANGUAGE CXX C_STANDARD 11 C_STANDARD_REQUIRED YES)
    target_link_libraries(test_rocksdb_c PRIVATE axiom_rocksdb_c axiom_c)
    add_test(NAME rocksdb_c COMMAND test_rocksdb_c)
    set_tests_properties(rocksdb_c PROPERTIES TIMEOUT 120)
    find_program(AXIOM_GO go)
    if(AXIOM_GO)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/.cmake/api/v1/query/codemodel-v2 "")
        add_test(NAME rocksdb_c_go COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/compat/run_grocksdb.py
            --go ${AXIOM_GO} --source ${CMAKE_CURRENT_SOURCE_DIR} --build ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(rocksdb_c_go PROPERTIES TIMEOUT 300)
    endif()
    find_program(AXIOM_RUSTC rustc)
    if(AXIOM_RUSTC)
        set(_rust_fixture ${CMAKE_CURRENT_BINARY_DIR}/libaxiom_rust_compat_fixture.a)
        add_custom_command(OUTPUT ${_rust_fixture}
            COMMAND ${AXIOM_RUSTC} --edition=2021 --crate-type=staticlib
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/compat/rust/lib.rs -o ${_rust_fixture}
            DEPENDS tests/compat/rust/lib.rs tests/compat/rust/upstream_internal.rs VERBATIM)
        add_custom_target(axiom_rust_compat_fixture_build DEPENDS ${_rust_fixture})
        add_library(axiom_rust_compat_fixture STATIC IMPORTED)
        set_target_properties(axiom_rust_compat_fixture PROPERTIES IMPORTED_LOCATION ${_rust_fixture})
        add_dependencies(axiom_rust_compat_fixture axiom_rust_compat_fixture_build)
        add_executable(test_rocksdb_c_rust tests/test_rocksdb_c_rust.c)
        set_target_properties(test_rocksdb_c_rust PROPERTIES LINKER_LANGUAGE CXX C_STANDARD 11 C_STANDARD_REQUIRED YES)
        target_link_libraries(test_rocksdb_c_rust PRIVATE axiom_rust_compat_fixture axiom_rocksdb_c axiom_c ${CMAKE_DL_LIBS})
        add_test(NAME rocksdb_c_rust COMMAND test_rocksdb_c_rust)
        set_tests_properties(rocksdb_c_rust PROPERTIES TIMEOUT 120)
    endif()
    add_executable(test_sync_wal tests/test_sync_wal.cpp)
    target_link_libraries(test_sync_wal PRIVATE axiom_core)
    target_link_options(test_sync_wal PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_test(NAME sync_wal COMMAND test_sync_wal)
    set_tests_properties(sync_wal PROPERTIES TIMEOUT 90)
    add_executable(test_server_metadata_checkpoint tests/test_server_metadata_checkpoint.cpp)
    target_link_libraries(test_server_metadata_checkpoint PRIVATE axiom_core)
    add_test(NAME server_metadata_checkpoint COMMAND test_server_metadata_checkpoint)
    set_tests_properties(server_metadata_checkpoint PROPERTIES TIMEOUT 90)
    add_executable(test_c_api tests/test_c_api.c)
    set_target_properties(test_c_api PROPERTIES LINKER_LANGUAGE CXX C_STANDARD 11 C_STANDARD_REQUIRED YES)
    target_link_libraries(test_c_api PRIVATE axiom_c)
    add_test(NAME c_api COMMAND test_c_api)
    set_tests_properties(c_api PROPERTIES TIMEOUT 120)
    foreach(c_api_extension transactions admin callbacks)
        add_executable(test_c_api_${c_api_extension} tests/test_c_api_${c_api_extension}.c)
        set_target_properties(test_c_api_${c_api_extension} PROPERTIES
            LINKER_LANGUAGE CXX C_STANDARD 11 C_STANDARD_REQUIRED YES)
        target_link_libraries(test_c_api_${c_api_extension} PRIVATE axiom_c)
        add_test(NAME c_api_${c_api_extension} COMMAND test_c_api_${c_api_extension})
        set_tests_properties(c_api_${c_api_extension} PROPERTIES TIMEOUT 120)
    endforeach()
    add_executable(test_statistics tests/test_statistics.cpp)
    target_link_libraries(test_statistics PRIVATE axiom_core)
    add_test(NAME statistics COMMAND test_statistics)
    set_tests_properties(statistics PROPERTIES TIMEOUT 120)
    add_executable(test_relational_layer tests/test_relational_layer.cpp)
    target_link_libraries(test_relational_layer PRIVATE axiom_relational)
    add_executable(test_relational_foreign_keys tests/test_relational_foreign_keys.cpp)
    target_link_libraries(test_relational_foreign_keys PRIVATE axiom_relational)
    add_executable(test_relational_order_fk_load tests/test_relational_order_fk_load.cpp)
    target_link_libraries(test_relational_order_fk_load PRIVATE axiom_relational)
    add_test(NAME relational_order_fk_load COMMAND test_relational_order_fk_load)
    set_tests_properties(relational_order_fk_load PROPERTIES TIMEOUT 60)
    add_executable(test_transaction_empty_range tests/test_transaction_empty_range.cpp)
    target_link_libraries(test_transaction_empty_range PRIVATE axiom_core)
    foreach(predicate_test relational_foreign_keys transaction_empty_range)
        add_test(NAME ${predicate_test} COMMAND test_${predicate_test})
        add_test(NAME ${predicate_test}_wal_off COMMAND test_${predicate_test} --wal-off)
        add_test(NAME ${predicate_test}_streaming COMMAND test_${predicate_test})
        set_tests_properties(${predicate_test} ${predicate_test}_wal_off
            ${predicate_test}_streaming PROPERTIES TIMEOUT 240)
        set_tests_properties(${predicate_test}_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    endforeach()
    add_executable(relational_protocol tests/relational_protocol.cpp)
    target_link_libraries(relational_protocol PRIVATE axiom_relational)
    add_test(NAME relational_layer COMMAND test_relational_layer)
    add_test(NAME relational_layer_wal_off COMMAND test_relational_layer --wal-off)
    add_test(NAME relational_layer_streaming COMMAND test_relational_layer)
    add_test(NAME relational_layer_wal_off_streaming COMMAND test_relational_layer --wal-off)
    set_tests_properties(relational_layer_streaming relational_layer_wal_off_streaming
        PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    set_tests_properties(relational_layer relational_layer_wal_off relational_layer_streaming
        relational_layer_wal_off_streaming PROPERTIES TIMEOUT 240)
    add_executable(test_pool_database_namespaces tests/test_pool_database_namespaces.cpp)
    target_link_libraries(test_pool_database_namespaces PRIVATE axiom_core)
    add_test(NAME pool_database_namespaces COMMAND test_pool_database_namespaces)
    add_test(NAME pool_database_namespaces_streaming COMMAND test_pool_database_namespaces)
    set_tests_properties(pool_database_namespaces pool_database_namespaces_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(pool_database_namespaces_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_options_file tests/test_options_file.cpp)
    target_link_libraries(test_options_file PRIVATE axiom_core)
    add_dependencies(test_options_file axiom-tool)
    add_test(NAME options_file COMMAND test_options_file $<TARGET_FILE:axiom-tool>)
    set_tests_properties(options_file PROPERTIES TIMEOUT 120)
    add_executable(test_backup tests/test_backup.cpp)
    target_link_libraries(test_backup PRIVATE axiom_core)
    add_test(NAME backup COMMAND test_backup)
    add_test(NAME backup_streaming COMMAND test_backup)
    set_tests_properties(backup backup_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(backup_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_encoding tests/test_encoding.cpp)
    target_link_libraries(test_encoding PRIVATE axiom_core)
    add_test(NAME encoding COMMAND test_encoding)
    set_tests_properties(encoding PROPERTIES TIMEOUT 30)
    add_executable(test_checkpoint tests/test_checkpoint.cpp)
    target_link_libraries(test_checkpoint PRIVATE axiom_core)
    add_test(NAME checkpoint COMMAND test_checkpoint)
    add_test(NAME checkpoint_streaming COMMAND test_checkpoint)
    set_tests_properties(checkpoint checkpoint_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(checkpoint_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_ingest tests/test_ingest.cpp)
    target_link_libraries(test_ingest PRIVATE axiom_core)
    add_test(NAME ingest COMMAND test_ingest)
    add_test(NAME ingest_streaming COMMAND test_ingest)
    set_tests_properties(ingest ingest_streaming PROPERTIES TIMEOUT 120)
    add_executable(test_external_hash_partitions tests/test_external_hash_partitions.cpp)
    target_link_libraries(test_external_hash_partitions PRIVATE axiom_core)
    target_link_options(test_external_hash_partitions PRIVATE "-Wl,--wrap=mmap" "-Wl,--wrap=munmap")
    add_test(NAME external_hash_partitions COMMAND test_external_hash_partitions)
    set_tests_properties(external_hash_partitions PROPERTIES TIMEOUT 120)
    add_executable(test_ingest_grouped_routes tests/test_ingest_grouped_routes.cpp)
    target_link_libraries(test_ingest_grouped_routes PRIVATE axiom_core)
    add_test(NAME ingest_grouped_routes COMMAND test_ingest_grouped_routes)
    set_tests_properties(ingest_grouped_routes PROPERTIES TIMEOUT 300)
    add_executable(test_ingest_generation_progress tests/test_ingest_generation_progress.cpp)
    target_link_libraries(test_ingest_generation_progress PRIVATE axiom_core)
    add_test(NAME ingest_generation_progress COMMAND test_ingest_generation_progress)
    set_tests_properties(ingest_generation_progress PROPERTIES TIMEOUT 180)
    add_executable(test_range_export tests/test_range_export.cpp)
    target_link_libraries(test_range_export PRIVATE axiom_core)
    add_test(NAME range_export COMMAND test_range_export)
    set_tests_properties(range_export PROPERTIES TIMEOUT 120)
    add_executable(range_move_bench bench/range_move_bench.cpp)
    target_link_libraries(range_move_bench PRIVATE axiom_core)
    add_executable(reopen_bench bench/reopen_bench.cpp)
    target_link_libraries(reopen_bench PRIVATE axiom_core)
    set_tests_properties(ingest_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_sst_file_writer tests/test_sst_file_writer.cpp)
    target_link_libraries(test_sst_file_writer PRIVATE axiom_core)
    add_test(NAME sst_file_writer COMMAND test_sst_file_writer)
    set_tests_properties(sst_file_writer PROPERTIES TIMEOUT 120)
    add_executable(test_column_families tests/test_column_families.cpp)
    target_link_libraries(test_column_families PRIVATE axiom_core)
    add_test(NAME column_families COMMAND test_column_families)
    add_test(NAME column_families_streaming COMMAND test_column_families)
    add_executable(test_transactions tests/test_transactions.cpp)
    add_executable(test_model_random tests/test_model_random.cpp)
    target_link_libraries(test_model_random PRIVATE axiom_core)
    add_executable(test_model_concurrent tests/test_model_concurrent.cpp)
    target_link_libraries(test_model_concurrent PRIVATE axiom_core)
    add_executable(test_stress_mixed tests/test_stress_mixed.cpp)
    target_link_libraries(test_stress_mixed PRIVATE axiom_core)
    add_executable(test_file_input_model tests/test_file_input_model.cpp)
    target_link_libraries(test_file_input_model PRIVATE axiom_core)
    add_executable(test_model_soak tests/test_model_soak.cpp)
    target_link_libraries(test_model_soak PRIVATE axiom_core)
    add_executable(test_crash_model tests/test_crash_model.cpp)
    target_link_libraries(test_crash_model PRIVATE axiom_core)
    add_executable(legacy_upgrade_current tests/legacy_upgrade_probe.cpp)
    target_compile_definitions(legacy_upgrade_current PRIVATE AXIOM_UPGRADE_READER=1)
    target_link_libraries(legacy_upgrade_current PRIVATE axiom_core)
    add_executable(test_power_loss_model tests/test_power_loss_model.cpp tests/support/power_loss_overlay.cpp)
    target_link_libraries(test_power_loss_model PRIVATE axiom_core)
    target_link_options(test_power_loss_model PRIVATE
        "-Wl,--wrap=pwrite" "-Wl,--wrap=write" "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_executable(test_registry_power_loss tests/test_registry_power_loss.cpp tests/support/power_loss_overlay.cpp)
    target_link_libraries(test_registry_power_loss PRIVATE axiom_core)
    target_link_options(test_registry_power_loss PRIVATE
        "-Wl,--wrap=pwrite" "-Wl,--wrap=write" "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_executable(test_flush_power_loss tests/test_flush_power_loss.cpp
        tests/support/power_loss_overlay.cpp tests/support/flush_loss_scope.cpp)
    target_link_libraries(test_flush_power_loss PRIVATE axiom_core)
    target_link_options(test_flush_power_loss PRIVATE
        "-Wl,--wrap=pwrite" "-Wl,--wrap=write" "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync"
        "-Wl,--wrap=_ZN5axiom7storage4openEPKcij" "-Wl,--wrap=_ZN5axiom7storage5closeEi"
        "-Wl,--wrap=_ZN5axiom7storage5writeEiPKvm" "-Wl,--wrap=_ZN5axiom7storage6pwriteEiPKvml")
    add_executable(test_registry_directory_loss tests/test_registry_directory_loss.cpp)
    target_link_libraries(test_registry_directory_loss PRIVATE axiom_core)
    target_link_options(test_registry_directory_loss PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=rename")
    add_executable(test_power_loss_overlay tests/test_power_loss_overlay.cpp tests/support/power_loss_overlay.cpp)
    target_link_options(test_power_loss_overlay PRIVATE
        "-Wl,--wrap=pwrite" "-Wl,--wrap=write" "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    foreach(flush_loss_mode drop subset tear)
        add_test(NAME power_loss_flush_${flush_loss_mode}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_flush_power_loss.py
            --binary $<TARGET_FILE:test_flush_power_loss> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
            --mode ${flush_loss_mode})
        set_tests_properties(power_loss_flush_${flush_loss_mode} PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
        foreach(compaction_loss_boundary 1 2)
            add_test(NAME power_loss_compaction_${flush_loss_mode}_${compaction_loss_boundary}
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_flush_power_loss.py
                --binary $<TARGET_FILE:test_flush_power_loss> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                --mode ${flush_loss_mode} --operation compaction --boundary ${compaction_loss_boundary})
            set_tests_properties(power_loss_compaction_${flush_loss_mode}_${compaction_loss_boundary}
                PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
        endforeach()
    endforeach()
    add_test(NAME power_loss_overlay_contract
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_power_loss_overlay.py
        --binary $<TARGET_FILE:test_power_loss_overlay> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures)
    set_tests_properties(power_loss_overlay_contract PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    foreach(registry_program create drop)
        foreach(registry_phase temp-lost temp-partial rename-lost rename-kept)
            set(registry_directory_name registry_directory_${registry_program}_${registry_phase})
            add_test(NAME ${registry_directory_name}
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_registry_directory_loss.py
                --binary $<TARGET_FILE:test_registry_directory_loss> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                --program ${registry_program} --phase ${registry_phase})
            set_tests_properties(${registry_directory_name} PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
        endforeach()
        foreach(registry_mode drop subset tear)
            foreach(registry_boundary 1 2 3)
                set(registry_loss_name power_loss_registry_${registry_program}_${registry_mode}_${registry_boundary})
                add_test(NAME ${registry_loss_name}
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_registry_power_loss.py
                    --binary $<TARGET_FILE:test_registry_power_loss> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                    --program ${registry_program} --mode ${registry_mode} --boundary ${registry_boundary} --seed 1)
                set_tests_properties(${registry_loss_name} PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
            endforeach()
        endforeach()
    endforeach()
    foreach(model_backend directory pool)
        add_test(NAME stress_mixed_${model_backend}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_stress_mixed.py
            --binary $<TARGET_FILE:test_stress_mixed> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
            --backend ${model_backend} --seed 17 --seconds 15 --threads 32 --keys 16
            --value-bytes 12000 --timeout-seconds 90)
        set_tests_properties(stress_mixed_${model_backend} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        add_test(NAME file_input_model_${model_backend}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_file_input_model.py
            --binary $<TARGET_FILE:test_file_input_model> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
            --backend ${model_backend} --seed 17 --cases 200 --value-bytes 12000 --timeout-seconds 120)
        set_tests_properties(file_input_model_${model_backend} PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
        foreach(model_routing normal streaming)
            set(concurrent_model_name model_concurrent_${model_backend}_${model_routing})
            add_test(NAME ${concurrent_model_name}
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_concurrent_model.py
                --binary $<TARGET_FILE:test_model_concurrent> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                --backend ${model_backend} --seed 17 --rounds 16 --keys 16 --value-bytes 12000
                --timeout-seconds 120)
            set_tests_properties(${concurrent_model_name} PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
            if(model_routing STREQUAL "streaming")
                set_tests_properties(${concurrent_model_name} PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
            endif()
        endforeach()
        set(power_loss_boundaries 1)
        if(model_backend STREQUAL "pool")
            list(APPEND power_loss_boundaries 2)
        endif()
        foreach(power_loss_boundary IN LISTS power_loss_boundaries)
            foreach(power_loss_program batch transaction)
                foreach(power_loss_mode drop subset tear)
                    set(power_loss_name power_loss_${model_backend}_${power_loss_program}_${power_loss_mode}_${power_loss_boundary})
                    add_test(NAME ${power_loss_name}
                        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_power_loss_fixture.py
                        --binary $<TARGET_FILE:test_power_loss_model> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                        --backend ${model_backend} --program ${power_loss_program} --mode ${power_loss_mode}
                        --boundary ${power_loss_boundary} --seed 1)
                    set_tests_properties(${power_loss_name} PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
                endforeach()
            endforeach()
        endforeach()
        add_test(NAME crash_model_${model_backend}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_model_fixture.py
            --binary $<TARGET_FILE:test_crash_model> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
            --backend ${model_backend} --durability wal --seed 5 --operations 200
            --keys 16 --snapshots 1 --value-bytes 12000 --crash-after-acks 7 --timeout-ms 30000)
        set_tests_properties(crash_model_${model_backend} PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
        foreach(model_durability wal nowal)
            add_test(NAME model_random_${model_backend}_${model_durability}
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_model_fixture.py
                --binary $<TARGET_FILE:test_model_random> --parent ${CMAKE_CURRENT_BINARY_DIR}/model-fixtures
                --backend ${model_backend} --durability ${model_durability}
                --seed 1 --operations 200 --keys 16 --snapshots 2 --value-bytes 12000)
            set_tests_properties(model_random_${model_backend}_${model_durability}
                PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
        endforeach()
    endforeach()
    add_executable(test_transaction_multiget tests/test_transaction_multiget.cpp)
    target_link_libraries(test_transaction_multiget PRIVATE axiom_core)
    add_test(NAME transaction_multiget COMMAND test_transaction_multiget)
    add_test(NAME transaction_multiget_streaming COMMAND test_transaction_multiget)
    set_tests_properties(transaction_multiget transaction_multiget_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(transaction_multiget_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_database_merge tests/test_database_merge.cpp)
    add_executable(test_compaction_filter tests/test_compaction_filter.cpp)
    add_executable(test_ttl tests/test_ttl.cpp)
    target_link_libraries(test_ttl PRIVATE axiom_core)
    add_test(NAME ttl COMMAND test_ttl)
    add_test(NAME ttl_streaming COMMAND test_ttl)
    set_tests_properties(ttl ttl_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(ttl_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")

    add_executable(test_manual_compaction tests/test_manual_compaction.cpp)
    target_link_libraries(test_manual_compaction PRIVATE axiom_core)
    add_test(NAME manual_compaction COMMAND test_manual_compaction)
    add_test(NAME manual_compaction_streaming COMMAND test_manual_compaction)
    set_tests_properties(manual_compaction manual_compaction_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(manual_compaction_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    target_link_libraries(test_compaction_filter PRIVATE axiom_core)
    add_test(NAME compaction_filter COMMAND test_compaction_filter)
    add_test(NAME compaction_filter_streaming COMMAND test_compaction_filter)
    set_tests_properties(compaction_filter compaction_filter_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(compaction_filter_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    target_link_libraries(test_database_merge PRIVATE axiom_core)
    add_test(NAME database_merge COMMAND test_database_merge)
    add_test(NAME database_merge_streaming COMMAND test_database_merge)
    set_tests_properties(database_merge database_merge_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(database_merge_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    target_link_libraries(test_transactions PRIVATE axiom_core)
    add_test(NAME transactions COMMAND test_transactions)
    add_test(NAME transactions_streaming COMMAND test_transactions)
    set_tests_properties(transactions transactions_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(transactions_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_transaction_write_set tests/test_transaction_write_set.cpp)
    target_include_directories(test_transaction_write_set PRIVATE include)
    add_test(NAME transaction_write_set COMMAND test_transaction_write_set)
    add_executable(test_transaction_lock_manager tests/test_transaction_lock_manager.cpp)
    add_executable(test_snapshot_mutation_gate tests/test_snapshot_mutation_gate.cpp)
    target_include_directories(test_snapshot_mutation_gate PRIVATE include)
    target_link_libraries(test_snapshot_mutation_gate PRIVATE pthread)
    add_test(NAME snapshot_mutation_gate COMMAND test_snapshot_mutation_gate)
    set_tests_properties(snapshot_mutation_gate PROPERTIES TIMEOUT 15)
    target_include_directories(test_transaction_lock_manager PRIVATE include)
    target_link_libraries(test_transaction_lock_manager PRIVATE pthread)
    add_test(NAME transaction_lock_manager COMMAND test_transaction_lock_manager)
    set_tests_properties(transaction_lock_manager PROPERTIES TIMEOUT 30)
    add_executable(test_merge_accumulator tests/test_merge_accumulator.cpp)
    target_link_libraries(test_merge_accumulator PRIVATE axiom_core)
    add_test(NAME merge_accumulator COMMAND test_merge_accumulator)
    set_tests_properties(merge_accumulator PROPERTIES TIMEOUT 30)
    set_tests_properties(column_families column_families_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(column_families_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_database_snapshots tests/test_database_snapshots.cpp)
    target_link_libraries(test_database_snapshots PRIVATE axiom_core)
    add_test(NAME database_snapshots COMMAND test_database_snapshots)
    add_test(NAME database_snapshots_streaming COMMAND test_database_snapshots)
    set_tests_properties(database_snapshots database_snapshots_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(database_snapshots_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_database_scan_bounds tests/test_database_scan_bounds.cpp)
    target_link_libraries(test_database_scan_bounds PRIVATE axiom_core)
    add_test(NAME database_scan_bounds COMMAND test_database_scan_bounds)
    set_tests_properties(database_scan_bounds PROPERTIES TIMEOUT 120)
    add_executable(test_scan_session tests/test_scan_session.cpp)
    target_link_libraries(test_scan_session PRIVATE axiom_core)
    add_test(NAME scan_session COMMAND test_scan_session)

    add_executable(test_scan_merge_heap tests/test_scan_merge_heap.cpp)
    target_include_directories(test_scan_merge_heap PRIVATE include)
    add_test(NAME scan_merge_heap COMMAND test_scan_merge_heap)
    set_tests_properties(scan_session PROPERTIES TIMEOUT 120)
    add_executable(test_scan_buffer_fill tests/test_scan_buffer_fill.cpp)
    target_link_libraries(test_scan_buffer_fill PRIVATE axiom_core)
    target_link_options(test_scan_buffer_fill PRIVATE "-Wl,--wrap=io_uring_submit")
    add_test(NAME scan_buffer_fill COMMAND test_scan_buffer_fill)
    set_tests_properties(scan_buffer_fill PROPERTIES TIMEOUT 120)
    add_executable(test_parallel_model_verify tests/test_parallel_model_verify.cpp)
    target_link_libraries(test_parallel_model_verify PRIVATE axiom_core)
    add_test(NAME parallel_model_verify COMMAND test_parallel_model_verify)
    set_tests_properties(parallel_model_verify PROPERTIES TIMEOUT 120)
    add_executable(test_database_io_close tests/test_database_io_close.cpp)
    add_executable(test_database_governor_shutdown tests/test_database_governor_shutdown.cpp)
    target_link_libraries(test_database_governor_shutdown PRIVATE axiom_core)
    add_test(NAME database_governor_shutdown COMMAND test_database_governor_shutdown)
    set_tests_properties(database_governor_shutdown PROPERTIES TIMEOUT 30)
    add_executable(test_wal_flush_coverage tests/test_wal_flush_coverage.cpp)
    add_executable(test_wal_tail_recovery tests/test_wal_tail_recovery.cpp)
    target_link_libraries(test_wal_tail_recovery PRIVATE axiom_core)
    target_link_options(test_wal_tail_recovery PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_test(NAME wal_tail_recovery COMMAND test_wal_tail_recovery)
    set_tests_properties(wal_tail_recovery PROPERTIES TIMEOUT 180)
    add_executable(test_wal_replay_order tests/test_wal_replay_order.cpp)
    target_link_libraries(test_wal_replay_order PRIVATE axiom_core)
    add_test(NAME wal_replay_order COMMAND test_wal_replay_order)
    set_tests_properties(wal_replay_order PROPERTIES TIMEOUT 120)
    add_executable(test_column_family_drop_wal tests/test_column_family_drop_wal.cpp)
    target_link_libraries(test_column_family_drop_wal PRIVATE axiom_core)
    target_link_options(test_column_family_drop_wal PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_test(NAME column_family_drop_wal COMMAND test_column_family_drop_wal)
    add_test(NAME column_family_drop_wal_streaming COMMAND test_column_family_drop_wal)
    set_tests_properties(column_family_drop_wal column_family_drop_wal_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(column_family_drop_wal_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    foreach(feature column_families transactions transaction_multiget database_merge
                    ttl compaction_filter manual_compaction backup)
        add_test(NAME ${feature}_wal COMMAND test_${feature} --wal)
        add_test(NAME ${feature}_wal_streaming COMMAND test_${feature} --wal)
        set_tests_properties(${feature}_wal ${feature}_wal_streaming PROPERTIES TIMEOUT 180)
        set_tests_properties(${feature}_wal_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    endforeach()
    add_executable(test_wal_durability tests/test_wal_durability.cpp)
    target_link_libraries(test_wal_durability PRIVATE axiom_core)
    target_link_options(test_wal_durability PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_test(NAME wal_durability COMMAND test_wal_durability)
    set_tests_properties(wal_durability PROPERTIES TIMEOUT 180)
    target_link_libraries(test_wal_flush_coverage PRIVATE axiom_core)
    target_link_options(test_wal_flush_coverage PRIVATE "-Wl,--wrap=fsync")
    add_test(NAME wal_flush_coverage COMMAND test_wal_flush_coverage)
    set_tests_properties(wal_flush_coverage PROPERTIES TIMEOUT 90)
    target_link_libraries(test_database_io_close PRIVATE axiom_core)
    add_test(NAME database_io_close COMMAND test_database_io_close)
    set_tests_properties(database_io_close PROPERTIES TIMEOUT 90)
    add_test(NAME database_io_close_sst_extent COMMAND test_database_io_close --truncated-sst)
    set_tests_properties(database_io_close_sst_extent PROPERTIES TIMEOUT 90)
    add_test(NAME database_io_close_compaction_data COMMAND test_database_io_close async-pwrite)
    add_test(NAME database_io_close_compaction_journal COMMAND test_database_io_close stream-route-write)
    add_test(NAME database_io_close_compaction_fragment COMMAND test_database_io_close async-pwrite --durable-fragments)
    add_test(NAME database_io_close_compaction_active_routes COMMAND test_database_io_close stream-route-write --active-routes)
    add_test(NAME database_close_compaction_stream COMMAND test_database_io_close healthy-stop)
    add_test(NAME database_close_compaction_fragment COMMAND test_database_io_close healthy-stop --durable-fragments)
    add_test(NAME database_close_compaction_active_routes COMMAND test_database_io_close healthy-stop --active-routes)
    set_tests_properties(database_io_close_compaction_data database_io_close_compaction_journal
        database_io_close_compaction_fragment
        database_io_close_compaction_active_routes
        database_close_compaction_stream database_close_compaction_fragment database_close_compaction_active_routes
        PROPERTIES TIMEOUT 240)
    add_executable(test_compaction_versions tests/test_compaction_versions.cpp)
    target_link_libraries(test_compaction_versions PRIVATE axiom_core)
    add_test(NAME compaction_versions COMMAND test_compaction_versions)
    set_tests_properties(compaction_versions PROPERTIES TIMEOUT 120)
    add_executable(test_write_batch tests/test_write_batch.cpp)
    target_link_libraries(test_write_batch PRIVATE axiom_core)
    add_test(NAME write_batch COMMAND test_write_batch)
    add_executable(test_write_sequence_domain tests/test_write_sequence_domain.cpp)
    target_include_directories(test_write_sequence_domain PRIVATE include)
    target_link_libraries(test_write_sequence_domain PRIVATE pthread)
    add_test(NAME write_sequence_domain COMMAND test_write_sequence_domain)
    set_tests_properties(write_sequence_domain PROPERTIES TIMEOUT 30)
    add_executable(test_snapshot_registry tests/test_snapshot_registry.cpp)
    target_link_libraries(test_snapshot_registry PRIVATE axiom_core)
    add_test(NAME snapshot_registry COMMAND test_snapshot_registry)
    set_tests_properties(snapshot_registry PROPERTIES TIMEOUT 30)
    add_executable(test_scan_empty_owner_release tests/test_scan_empty_owner_release.cpp)
    target_link_libraries(test_scan_empty_owner_release PRIVATE axiom_core)
    target_link_options(test_scan_empty_owner_release PRIVATE "-Wl,--wrap=pread")
    add_test(NAME scan_empty_owner_release COMMAND test_scan_empty_owner_release)
    add_test(NAME scan_empty_owner_release_streaming COMMAND test_scan_empty_owner_release)
    set_tests_properties(scan_empty_owner_release scan_empty_owner_release_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(scan_empty_owner_release_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_point_read_owner_release tests/test_point_read_owner_release.cpp)
    target_link_libraries(test_point_read_owner_release PRIVATE axiom_core)
    target_link_options(test_point_read_owner_release PRIVATE "-Wl,--wrap=pread")
    add_test(NAME point_read_owner_release COMMAND test_point_read_owner_release)
    add_test(NAME point_read_owner_release_streaming COMMAND test_point_read_owner_release)
    set_tests_properties(point_read_owner_release point_read_owner_release_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(point_read_owner_release_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_batched_memory_probe tests/test_batched_memory_probe.cpp)
    target_link_libraries(test_batched_memory_probe PRIVATE axiom_core)
    add_test(NAME batched_memory_probe COMMAND test_batched_memory_probe)
    add_test(NAME batched_memory_probe_streaming COMMAND test_batched_memory_probe)
    set_tests_properties(batched_memory_probe batched_memory_probe_streaming PROPERTIES TIMEOUT 120)
    set_tests_properties(batched_memory_probe_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")
    add_executable(test_memtable_history_budget tests/test_memtable_history_budget.cpp)
    target_link_libraries(test_memtable_history_budget PRIVATE axiom_core)
    target_link_options(test_memtable_history_budget PRIVATE "-Wl,--wrap=mmap")
    add_test(NAME memtable_history_budget COMMAND test_memtable_history_budget)
    add_executable(test_memtable_order_pressure tests/test_memtable_order_pressure.cpp)
    target_link_libraries(test_memtable_order_pressure PRIVATE axiom_core)
    add_test(NAME memtable_order_pressure COMMAND test_memtable_order_pressure)
    set_tests_properties(memtable_history_budget PROPERTIES TIMEOUT 30)
    add_executable(test_flush_version_groups tests/test_flush_version_groups.cpp)
    target_link_libraries(test_flush_version_groups PRIVATE axiom_core)
    add_test(NAME flush_version_groups COMMAND test_flush_version_groups)
    set_tests_properties(flush_version_groups PROPERTIES TIMEOUT 120)

    add_executable(test_range_tombstone_index tests/test_range_tombstone_index.cpp)
    target_include_directories(test_range_tombstone_index PRIVATE include)
    target_link_libraries(test_range_tombstone_index PRIVATE axiom_core)
    add_test(NAME range_tombstone_index COMMAND test_range_tombstone_index)
    set_tests_properties(range_tombstone_index PROPERTIES TIMEOUT 30)
    add_executable(test_range_tombstone_codec tests/test_range_tombstone_codec.cpp)
    target_link_libraries(test_range_tombstone_codec PRIVATE axiom_core)
    add_test(NAME range_tombstone_codec COMMAND test_range_tombstone_codec)
    set_tests_properties(range_tombstone_codec PROPERTIES TIMEOUT 30)
    add_executable(test_range_tombstone_metadata tests/test_range_tombstone_metadata.cpp)
    target_link_libraries(test_range_tombstone_metadata PRIVATE axiom_core)
    target_link_options(test_range_tombstone_metadata PRIVATE "-Wl,--wrap=fsync")
    add_test(NAME range_tombstone_metadata COMMAND test_range_tombstone_metadata)
    set_tests_properties(range_tombstone_metadata PROPERTIES TIMEOUT 30)

    add_executable(test_database_write_stalls tests/test_database_write_stalls.cpp)
    target_link_libraries(test_database_write_stalls PRIVATE axiom_core)
    add_test(NAME database_write_stalls COMMAND test_database_write_stalls)
    add_test(NAME database_write_stalls_coalesced COMMAND test_database_write_stalls --coalesced)
    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_test(NAME database_write_stalls_fused COMMAND test_database_write_stalls --fused)
    set_tests_properties(database_write_stalls database_write_stalls_coalesced
                         PROPERTIES TIMEOUT 120)

    add_executable(test_database_delete tests/test_database_delete.cpp)
    target_link_libraries(test_database_delete PRIVATE axiom_core)
    add_test(NAME database_delete COMMAND test_database_delete)
    set_tests_properties(database_delete PROPERTIES TIMEOUT 180)
    add_test(NAME database_range_reclamation COMMAND test_database_delete --ranges)
    set_tests_properties(database_range_reclamation PROPERTIES TIMEOUT 180)

    add_executable(test_database_range_delete tests/test_database_range_delete.cpp)
    target_link_libraries(test_database_range_delete PRIVATE axiom_core)
    add_test(NAME database_range_delete COMMAND test_database_range_delete)
    add_test(NAME database_range_delete_coalesced COMMAND test_database_range_delete --coalesced)
    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_test(NAME database_range_delete_fused COMMAND test_database_range_delete --fused)
    add_test(NAME database_range_empty_cohorts COMMAND test_database_range_delete --marker-only)
    set_tests_properties(database_range_delete database_range_delete_coalesced
                         database_range_empty_cohorts PROPERTIES TIMEOUT 180)

    add_executable(test_database_batch tests/test_database_batch.cpp)
    add_executable(test_owned_batch_publication tests/test_owned_batch_publication.cpp)
    target_link_libraries(test_owned_batch_publication PRIVATE axiom_core)
    add_test(NAME owned_batch_publication COMMAND test_owned_batch_publication)
    set_tests_properties(owned_batch_publication PROPERTIES TIMEOUT 60)
    add_test(NAME snapshot_rotation COMMAND test_owned_batch_publication --snapshot-rotation-only)
    set_tests_properties(snapshot_rotation PROPERTIES TIMEOUT 30)
    add_test(NAME tombstone_gc_progress COMMAND test_owned_batch_publication --tombstone-gc-progress-only)
    set_tests_properties(tombstone_gc_progress PROPERTIES TIMEOUT 30)
    add_test(NAME manual_generation_closure COMMAND test_owned_batch_publication --manual-generation-closure-only)
    set_tests_properties(manual_generation_closure PROPERTIES TIMEOUT 30)
    target_link_libraries(test_database_batch PRIVATE axiom_core)
    add_test(NAME database_batch COMMAND test_database_batch)
    add_test(NAME database_batch_keyshard COMMAND test_database_batch --parallel-keyshard)
    set_tests_properties(database_batch_keyshard PROPERTIES TIMEOUT 120)
    add_test(NAME database_batch_coalesced COMMAND test_database_batch --coalesced)
    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_test(NAME database_batch_fused COMMAND test_database_batch --fused)
    set_tests_properties(database_batch database_batch_coalesced
                         PROPERTIES TIMEOUT 180)
    add_executable(test_batch_flush tests/test_batch_flush.cpp)
    target_link_libraries(test_batch_flush PRIVATE axiom_core)
    add_test(NAME batch_flush COMMAND test_batch_flush)
    set_tests_properties(batch_flush PROPERTIES TIMEOUT 60)
    add_executable(test_database_get_probe tests/test_database_get_probe.cpp)
    target_link_libraries(test_database_get_probe PRIVATE axiom_core)
    add_test(NAME database_get_probe COMMAND test_database_get_probe)
    set_tests_properties(database_get_probe PROPERTIES TIMEOUT 60)

    add_executable(test_database_get_sequence tests/test_database_get_sequence.cpp)
    target_link_libraries(test_database_get_sequence PRIVATE axiom_core)
    add_test(NAME database_get_sequence COMMAND test_database_get_sequence)
    add_test(NAME database_resolved_read_independence COMMAND test_database_get_sequence --resolve-no-scheduling-locks)
    set_tests_properties(database_resolved_read_independence PROPERTIES TIMEOUT 120)
    add_test(NAME database_get_sequence_coalesced COMMAND test_database_get_sequence --coalesced)
    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_test(NAME database_get_sequence_fused COMMAND test_database_get_sequence --fused)
    set_tests_properties(database_get_sequence database_get_sequence_coalesced
                         PROPERTIES TIMEOUT 180)

    add_executable(test_storage_pool tests/test_storage_pool.cpp)
    target_link_libraries(test_storage_pool PRIVATE axiom_core)
    target_link_options(test_storage_pool PRIVATE "-Wl,--wrap=pwrite" "-Wl,--wrap=pread")
    add_test(NAME storage_pool COMMAND test_storage_pool)
    add_executable(test_storage_handles tests/test_storage_handles.cpp)
    target_link_libraries(test_storage_handles PRIVATE axiom_core)
    add_test(NAME storage_handles COMMAND test_storage_handles)
    add_executable(test_storage_append_sync tests/test_storage_append_sync.cpp)
    target_link_libraries(test_storage_append_sync PRIVATE axiom_core)
    target_link_options(test_storage_append_sync PRIVATE "-Wl,--wrap=pwrite" "-Wl,--wrap=fdatasync")
    add_test(NAME storage_append_sync COMMAND test_storage_append_sync)
    add_executable(test_database_pool tests/test_database_pool.cpp)
    target_link_libraries(test_database_pool PRIVATE axiom_core)
    add_test(NAME database_pool COMMAND test_database_pool)
    set_tests_properties(database_pool PROPERTIES TIMEOUT 180)
    add_test(NAME database_pool_small_cache COMMAND test_database_pool --small-cache)
    set_tests_properties(database_pool_small_cache PROPERTIES TIMEOUT 180)
    add_test(NAME rolling_bottom_pool COMMAND test_database_pool --rolling-bottom)
    set_tests_properties(rolling_bottom_pool PROPERTIES TIMEOUT 180)
    add_executable(test_l0_admission_curve
        tests/test_l0_admission_curve.cpp
    )
    target_link_libraries(test_l0_admission_curve PRIVATE axiom_core)
    add_test(NAME l0_admission_curve COMMAND test_l0_admission_curve)

    add_executable(test_fence_restart
        tests/test_fence_restart.cpp
    )
    target_link_libraries(test_fence_restart PRIVATE axiom_core)
    add_test(NAME fence_restart COMMAND test_fence_restart)
    set_tests_properties(fence_restart PROPERTIES
        ENVIRONMENT "AXIOM_FENCE_RESTART=1")

    add_executable(test_bucket_metadata_read_extent
        tests/test_bucket_metadata_read_extent.cpp
    )
    target_link_libraries(test_bucket_metadata_read_extent PRIVATE axiom_core)
    add_test(NAME bucket_metadata_read_extent
             COMMAND test_bucket_metadata_read_extent)

    add_executable(test_sst_read_extents tests/test_sst_read_extents.cpp)
    target_link_libraries(test_sst_read_extents PRIVATE axiom_core)
    add_test(NAME sst_read_extents COMMAND test_sst_read_extents)
    set_tests_properties(sst_read_extents PROPERTIES TIMEOUT 90)

    add_executable(test_database_get_boundary tests/test_database_get_boundary.cpp)
    target_link_libraries(test_database_get_boundary PRIVATE axiom_core)
    add_test(NAME database_get_boundary COMMAND test_database_get_boundary)
    add_test(NAME database_get_incomplete_record
             COMMAND test_database_get_boundary --incomplete-record)
    set_tests_properties(database_get_boundary database_get_incomplete_record
                         PROPERTIES TIMEOUT 120)

    add_executable(test_database_get_continuation tests/test_database_get_continuation.cpp)
    target_link_libraries(test_database_get_continuation PRIVATE axiom_core)
    add_test(NAME database_get_continuation COMMAND test_database_get_continuation)
    set_tests_properties(database_get_continuation PROPERTIES TIMEOUT 120)

    add_executable(test_bucket_metadata_heap_accounting
        tests/test_bucket_metadata_heap_accounting.cpp
    )
    target_link_libraries(test_bucket_metadata_heap_accounting PRIVATE axiom_core)
    add_test(NAME bucket_metadata_heap_accounting
             COMMAND test_bucket_metadata_heap_accounting)

    add_executable(test_heap_accounting
        tests/test_heap_accounting.cpp
    )
    target_link_libraries(test_heap_accounting PRIVATE axiom_core)
    add_test(NAME heap_accounting COMMAND test_heap_accounting)

    add_executable(test_runmeta_streaming
        tests/test_runmeta_streaming.cpp
    )
    target_link_libraries(test_runmeta_streaming PRIVATE axiom_core)
    add_test(NAME runmeta_streaming COMMAND test_runmeta_streaming)

    add_executable(test_runmeta_input_bounds tests/test_runmeta_input_bounds.cpp)
    target_link_libraries(test_runmeta_input_bounds PRIVATE axiom_core)
    target_link_options(test_runmeta_input_bounds PRIVATE "-Wl,--wrap=_Znwm")
    add_test(NAME runmeta_input_bounds COMMAND test_runmeta_input_bounds)
    set_tests_properties(runmeta_input_bounds PROPERTIES TIMEOUT 30)

    add_executable(test_record_input_bounds tests/test_record_input_bounds.cpp)
    target_link_libraries(test_record_input_bounds PRIVATE axiom_core)
    target_link_options(test_record_input_bounds PRIVATE "-Wl,--wrap=_Znwm")
    add_test(NAME record_input_bounds COMMAND test_record_input_bounds)
    set_tests_properties(record_input_bounds PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)

    add_executable(test_runmeta_compat_buffer tests/test_runmeta_compat_buffer.cpp)
    target_link_libraries(test_runmeta_compat_buffer PRIVATE axiom_core)
    target_link_options(test_runmeta_compat_buffer PRIVATE
        "-Wl,--wrap=write" "-Wl,--wrap=fsync" "-Wl,--wrap=close" "-Wl,--wrap=rename")
    add_test(NAME runmeta_compat_buffer COMMAND test_runmeta_compat_buffer)

    add_executable(test_runmeta_fragments
        tests/test_runmeta_fragments.cpp
    )
    target_link_libraries(test_runmeta_fragments PRIVATE axiom_core)
    # Observe/inject fsync only in this test binary; no production I/O hook.
    set_property(TARGET test_runmeta_fragments APPEND_STRING PROPERTY
        LINK_FLAGS " -Wl,--wrap=fsync")
    add_test(NAME runmeta_fragments COMMAND test_runmeta_fragments)

    add_executable(test_database_nowal_rotation
        tests/test_database_nowal_rotation.cpp
    )
    target_link_libraries(test_database_nowal_rotation PRIVATE axiom_core)
    add_test(NAME database_nowal_rotation COMMAND test_database_nowal_rotation)
    set_tests_properties(database_nowal_rotation PROPERTIES TIMEOUT 30)

    add_executable(test_flush_pipeline
        tests/test_flush_pipeline.cpp
    )
    target_link_libraries(test_flush_pipeline PRIVATE axiom_core)
    add_test(NAME flush_pipeline COMMAND test_flush_pipeline)
    add_test(NAME flush_pipeline_restart COMMAND test_flush_pipeline)
    set_tests_properties(flush_pipeline_restart PROPERTIES
        ENVIRONMENT "AXIOM_FENCE_RESTART=1")

    add_executable(test_flush_metadata_commit tests/test_flush_metadata_commit.cpp)
    target_link_libraries(test_flush_metadata_commit PRIVATE axiom_core)
    # Crash at actual filesystem boundaries, with no production fault hook.
    target_link_options(test_flush_metadata_commit PRIVATE
        "-Wl,--wrap=write" "-Wl,--wrap=rename")
    add_test(NAME flush_metadata_commit COMMAND test_flush_metadata_commit)
    add_test(NAME parallel_flush_metadata_commit
        COMMAND test_flush_metadata_commit --parallel)
    add_test(NAME typed_flush_metadata_commit
        COMMAND test_flush_metadata_commit --typed)
    add_test(NAME typed_parallel_flush_metadata_commit
        COMMAND test_flush_metadata_commit --parallel --typed)
    set_tests_properties(flush_metadata_commit parallel_flush_metadata_commit
        typed_flush_metadata_commit typed_parallel_flush_metadata_commit
        PROPERTIES TIMEOUT 30)

    foreach(flush_test async_page_writer io_retry_close flush_executor_coordinator flush_witness_coordinator flush_range_writer parallel_flush flush_workspace)
        add_executable(test_${flush_test} tests/test_${flush_test}.cpp)
        target_link_libraries(test_${flush_test} PRIVATE axiom_core)
        add_test(NAME ${flush_test} COMMAND test_${flush_test})
        set_tests_properties(${flush_test} PROPERTIES TIMEOUT 90)
    endforeach()

    add_executable(test_flush_compaction_handoff
        tests/test_flush_compaction_handoff.cpp
    )
    target_link_libraries(test_flush_compaction_handoff PRIVATE axiom_core)
    add_test(NAME flush_compaction_handoff
             COMMAND test_flush_compaction_handoff)
    set_tests_properties(flush_compaction_handoff PROPERTIES TIMEOUT 30)

    add_executable(test_page_checksums tests/test_page_checksums.cpp)
    target_link_libraries(test_page_checksums PRIVATE axiom_core)
    add_test(NAME page_checksums COMMAND test_page_checksums)
    add_executable(test_database_page_corruption tests/test_database_page_corruption.cpp)
    target_link_libraries(test_database_page_corruption PRIVATE axiom_core)
    target_compile_definitions(test_database_page_corruption PRIVATE AXIOM_CHECKSUM_TEST_WRAP=1)
    target_link_options(test_database_page_corruption PRIVATE "-Wl,--wrap=_ZN5axiom16VerifyRecordPageEPKvj")
    add_test(NAME database_page_corruption COMMAND test_database_page_corruption)
    add_test(NAME database_page_corruption_streaming COMMAND test_database_page_corruption)
    set_tests_properties(database_page_corruption_streaming PROPERTIES ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")

    add_executable(test_page_aligned_format
        tests/test_page_aligned_format.cpp
    )
    target_link_libraries(test_page_aligned_format PRIVATE axiom_core)
    add_test(NAME page_aligned_format COMMAND test_page_aligned_format)

    add_executable(test_sorted_run_reader_seek
        tests/test_sorted_run_reader_seek.cpp
    )
    target_link_libraries(test_sorted_run_reader_seek PRIVATE axiom_core)
    add_test(NAME sorted_run_reader_seek COMMAND test_sorted_run_reader_seek)

    add_executable(test_sorted_run_reader_view
        tests/test_sorted_run_reader_view.cpp
    )
    target_link_libraries(test_sorted_run_reader_view PRIVATE axiom_core)
    set_property(TARGET test_sorted_run_reader_view APPEND_STRING PROPERTY
        LINK_FLAGS " -Wl,--wrap=pread -Wl,--wrap=mmap -Wl,--wrap=munmap -Wl,--wrap=madvise")
    add_test(NAME sorted_run_reader_view COMMAND test_sorted_run_reader_view)
    set_tests_properties(sorted_run_reader_view PROPERTIES TIMEOUT 30)
    set_tests_properties(flush_pipeline PROPERTIES TIMEOUT 60)

    add_executable(test_trl_wide_retirement
        tests/test_trl_wide_retirement.cpp
    )
    target_link_libraries(test_trl_wide_retirement PRIVATE axiom_core)
    add_test(NAME trl_wide_retirement COMMAND test_trl_wide_retirement)

    add_executable(test_trl_frontier_multiplicity
        tests/test_trl_frontier_multiplicity.cpp
    )
    target_link_libraries(test_trl_frontier_multiplicity PRIVATE axiom_core)
    add_test(NAME trl_frontier_multiplicity
             COMMAND test_trl_frontier_multiplicity)

    add_executable(test_stable_refresh_mutation_provenance
        tests/test_stable_refresh_mutation_provenance.cpp)
    target_link_libraries(test_stable_refresh_mutation_provenance PRIVATE axiom_core)
    add_test(NAME stable_refresh_mutation_provenance
             COMMAND test_stable_refresh_mutation_provenance)
    set_tests_properties(stable_refresh_mutation_provenance PROPERTIES TIMEOUT 30)

    add_executable(test_replay_batch tests/test_replay_batch.cpp)
    target_link_libraries(test_replay_batch PRIVATE axiom_core)
    add_test(NAME replay_batch COMMAND test_replay_batch)
    set_tests_properties(replay_batch PROPERTIES TIMEOUT 60)

    add_executable(test_replay_bulk tests/test_replay_bulk.cpp)
    target_link_libraries(test_replay_bulk PRIVATE axiom_core)
    add_test(NAME replay_bulk COMMAND test_replay_bulk)
    add_test(NAME replay_bound_bottom COMMAND test_replay_bulk --bound-bottom)
    add_test(NAME replay_bulk_parallel COMMAND test_replay_bulk --parallel-input)
    set_tests_properties(replay_bulk PROPERTIES TIMEOUT 180)
    # Three complete representation oracles, each with the ordinary case limit.
    math(EXPR replay_bulk_parallel_timeout "3 * 180")
    set_tests_properties(replay_bulk_parallel PROPERTIES TIMEOUT ${replay_bulk_parallel_timeout})

    add_executable(test_published_route_sort
        tests/test_published_route_sort.cpp
    )
    target_include_directories(test_published_route_sort PRIVATE include)
    add_test(NAME published_route_sort COMMAND test_published_route_sort)

    add_executable(test_route_extent_reader tests/test_route_extent_reader.cpp)
    target_link_libraries(test_route_extent_reader PRIVATE axiom_core)
    add_test(NAME route_extent_reader COMMAND test_route_extent_reader)

    add_executable(test_published_sort_cycles tests/test_published_sort_cycles.cpp)
    target_include_directories(test_published_sort_cycles PRIVATE include)
    target_link_libraries(test_published_sort_cycles PRIVATE pthread)
    add_test(NAME published_sort_cycles COMMAND test_published_sort_cycles)

    # Bounded C11 reproduction tools; not additional performance test gates.
    add_executable(bench_published_route_sort tools/bench_published_route_sort.cpp)
    target_include_directories(bench_published_route_sort PRIVATE include)
    target_link_libraries(bench_published_route_sort PRIVATE pthread)
    add_executable(bench_trl_inplace_work tools/bench_trl_inplace_work.cpp)
    target_link_libraries(bench_trl_inplace_work PRIVATE axiom_core)
    add_executable(bench_trl_retire_work tools/bench_trl_retire_work.cpp)
    target_link_libraries(bench_trl_retire_work PRIVATE axiom_core)

    add_executable(test_flush_hash_sort tests/test_flush_hash_sort.cpp)
    target_include_directories(test_flush_hash_sort PRIVATE include)
    add_test(NAME flush_hash_sort COMMAND test_flush_hash_sort)

    add_executable(test_trl_widen_batch_routes
        tests/test_trl_widen_batch_routes.cpp
    )
    target_link_libraries(test_trl_widen_batch_routes PRIVATE axiom_core)
    add_test(NAME trl_widen_batch_routes
             COMMAND test_trl_widen_batch_routes)

    add_executable(test_trl_lazy_widen
        tests/test_trl_lazy_widen.cpp
    )
    target_link_libraries(test_trl_lazy_widen PRIVATE axiom_core)
    add_test(NAME trl_lazy_widen COMMAND test_trl_lazy_widen)

    add_executable(test_trl_fresh_incoming tests/test_trl_fresh_incoming.cpp)
    target_link_libraries(test_trl_fresh_incoming PRIVATE axiom_core)
    add_test(NAME trl_fresh_incoming COMMAND test_trl_fresh_incoming)

    add_executable(test_trl_reachable_incoming tests/test_trl_reachable_incoming.cpp)
    target_link_libraries(test_trl_reachable_incoming PRIVATE axiom_core)
    add_test(NAME trl_reachable_incoming COMMAND test_trl_reachable_incoming)
    set_tests_properties(trl_reachable_incoming PROPERTIES TIMEOUT 60)
    add_executable(test_trl_reachable_database tests/test_trl_reachable_database.cpp)
    target_link_libraries(test_trl_reachable_database PRIVATE axiom_core)
    add_test(NAME trl_reachable_database COMMAND test_trl_reachable_database)
    set_tests_properties(trl_reachable_database PROPERTIES TIMEOUT 180)

    add_executable(test_trl_empty_level_birth
        tests/test_trl_empty_level_birth.cpp
    )
    target_link_libraries(test_trl_empty_level_birth PRIVATE axiom_core)
    add_test(NAME trl_empty_level_birth COMMAND test_trl_empty_level_birth)

    add_executable(test_caller_slack tests/test_caller_slack.cpp)
    target_link_libraries(test_caller_slack PRIVATE axiom_core)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(test_caller_slack PRIVATE AXIOM_TEST_WRAP_CLOCK=1)
        target_link_options(test_caller_slack PRIVATE "LINKER:--wrap=clock_gettime")
    endif()
    add_test(NAME caller_slack COMMAND test_caller_slack)

    add_executable(test_database_owner_isolation tests/test_database_owner_isolation.cpp)
    target_link_libraries(test_database_owner_isolation PRIVATE axiom_core)
    add_test(NAME database_owner_isolation COMMAND test_database_owner_isolation)

    add_executable(test_io_transfer_ownership tests/test_io_transfer_ownership.cpp)
    target_link_libraries(test_io_transfer_ownership PRIVATE axiom_core)
    target_link_options(test_io_transfer_ownership PRIVATE "-Wl,--wrap=pwrite" "-Wl,--wrap=write")
    add_test(NAME io_transfer_ownership COMMAND test_io_transfer_ownership)
    set_tests_properties(io_transfer_ownership PROPERTIES TIMEOUT 60)

    add_executable(test_trl_staging_independence
        tests/test_trl_staging_independence.cpp
    )
    target_link_libraries(test_trl_staging_independence PRIVATE axiom_core)
    add_test(NAME trl_staging_independence COMMAND test_trl_staging_independence)
    set_tests_properties(trl_staging_independence PROPERTIES TIMEOUT 60)

    add_executable(test_trl_migration_concurrency tests/test_trl_migration_concurrency.cpp)
    target_link_libraries(test_trl_migration_concurrency PRIVATE axiom_core)
    target_link_options(test_trl_migration_concurrency PRIVATE "-Wl,--wrap=rinne_halloc")
    add_test(NAME trl_migration_concurrency COMMAND test_trl_migration_concurrency)
    set_tests_properties(trl_migration_concurrency PROPERTIES TIMEOUT 60)

    add_executable(test_trl_writer_admission tests/test_trl_writer_admission.cpp)
    target_link_libraries(test_trl_writer_admission PRIVATE axiom_core)
    target_link_options(test_trl_writer_admission PRIVATE
        "-Wl,--wrap=urcu_memb_synchronize_rcu" "-Wl,--wrap=sched_yield")
    add_test(NAME trl_writer_admission COMMAND test_trl_writer_admission)
    set_tests_properties(trl_writer_admission PROPERTIES TIMEOUT 60)

    add_executable(test_trl_value_visibility
        tests/test_trl_value_visibility.cpp
    )
    target_link_libraries(test_trl_value_visibility PRIVATE axiom_core)
    set_property(TARGET test_trl_value_visibility APPEND_STRING PROPERTY
        LINK_FLAGS " -Wl,--wrap=sched_yield")
    add_test(NAME trl_value_visibility COMMAND test_trl_value_visibility)
    set_tests_properties(trl_value_visibility PROPERTIES TIMEOUT 30)

    add_executable(test_trl_flush_packed
        tests/test_trl_flush_packed.cpp
    )
    target_link_libraries(test_trl_flush_packed PRIVATE axiom_core)
    add_test(NAME trl_flush_packed COMMAND test_trl_flush_packed)

    add_executable(test_trl_flush_lazy_batch
        tests/test_trl_flush_lazy_batch.cpp
    )
    target_link_libraries(test_trl_flush_lazy_batch PRIVATE axiom_core)
    add_test(NAME trl_flush_lazy_batch COMMAND test_trl_flush_lazy_batch)

    add_executable(test_rinne_donor_convoy tests/test_rinne_donor_convoy.cpp)
    target_link_libraries(test_rinne_donor_convoy PRIVATE rinne_rt)
    add_test(NAME rinne_donor_convoy COMMAND test_rinne_donor_convoy)
    set_tests_properties(rinne_donor_convoy PROPERTIES TIMEOUT 120)

    add_executable(test_rinne_scan_slot_reuse
        tests/test_rinne_scan_slot_reuse.cpp
    )
    target_link_libraries(test_rinne_scan_slot_reuse PRIVATE rinne_rt)
    add_test(NAME rinne_scan_slot_reuse
             COMMAND test_rinne_scan_slot_reuse)

    add_executable(test_rinne_memory_stats
        tests/test_rinne_memory_stats.cpp
    )
    target_link_libraries(test_rinne_memory_stats PRIVATE rinne_rt)
    add_test(NAME rinne_memory_stats COMMAND test_rinne_memory_stats)
    add_executable(test_rinne_batch_free tests/test_rinne_batch_free.cpp)
    target_link_libraries(test_rinne_batch_free PRIVATE rinne_rt)
    add_test(NAME rinne_batch_free COMMAND test_rinne_batch_free)
    set_tests_properties(rinne_batch_free PROPERTIES TIMEOUT 120)

    add_executable(test_handle_table_dense_reuse
        tests/test_handle_table_dense_reuse.cpp
    )
    target_link_libraries(test_handle_table_dense_reuse PRIVATE rinne_rt)
    add_test(NAME handle_table_dense_reuse
             COMMAND test_handle_table_dense_reuse)

    add_executable(test_process_memory
        tests/test_process_memory.cpp
    )
    target_link_libraries(test_process_memory PRIVATE axiom_core)
    add_test(NAME process_memory COMMAND test_process_memory)

    add_executable(test_trl_memory_accounting
        tests/test_trl_memory_accounting.cpp
    )
    target_link_libraries(test_trl_memory_accounting PRIVATE axiom_core)
    add_test(NAME trl_memory_accounting COMMAND test_trl_memory_accounting)

    add_executable(test_trl_min_known_bits tests/test_trl_min_known_bits.cpp)
    target_link_libraries(test_trl_min_known_bits PRIVATE axiom_core)
    add_test(NAME trl_min_known_bits COMMAND test_trl_min_known_bits)

    add_executable(test_trl_route_projection tests/test_trl_route_projection.cpp)
    target_link_libraries(test_trl_route_projection PRIVATE axiom_core)
    add_test(NAME trl_route_projection COMMAND test_trl_route_projection)

    add_executable(test_trl_governor_freeze
        tests/test_trl_governor_freeze.cpp
    )
    target_link_libraries(test_trl_governor_freeze PRIVATE axiom_core)
    add_test(NAME trl_governor_freeze COMMAND test_trl_governor_freeze)
    set_tests_properties(trl_governor_freeze PROPERTIES TIMEOUT 10)

    add_executable(test_trl_lazy_narrow tests/test_trl_lazy_narrow.cpp)
    target_link_libraries(test_trl_lazy_narrow PRIVATE axiom_core)
    target_link_options(test_trl_lazy_narrow PRIVATE "-Wl,--wrap=rinne_halloc")
    add_test(NAME trl_lazy_narrow COMMAND test_trl_lazy_narrow)
    set_tests_properties(trl_lazy_narrow PROPERTIES TIMEOUT 30)

    add_executable(test_trl_memory_geometry
        tests/test_trl_memory_geometry.cpp
    )
    target_link_libraries(test_trl_memory_geometry PRIVATE axiom_core)
    add_test(NAME trl_memory_geometry COMMAND test_trl_memory_geometry)

    add_executable(test_geometric_deepening
        tests/test_geometric_deepening.cpp
    )
    target_link_libraries(test_geometric_deepening PRIVATE axiom_core)
    add_test(NAME geometric_deepening COMMAND test_geometric_deepening)
    set_tests_properties(geometric_deepening PROPERTIES TIMEOUT 120)

    add_executable(test_rolling_bottom tests/test_rolling_bottom.cpp)
    target_link_libraries(test_rolling_bottom PRIVATE axiom_core)
    add_test(NAME rolling_bottom COMMAND test_rolling_bottom)
    set_tests_properties(rolling_bottom PROPERTIES TIMEOUT 180)
    add_test(NAME rolling_bottom_no_carry COMMAND test_rolling_bottom --no-carry)
    set_tests_properties(rolling_bottom_no_carry PROPERTIES TIMEOUT 180)

    add_executable(test_rolling_resident_fold tests/test_rolling_resident_fold.cpp)
    target_link_libraries(test_rolling_resident_fold PRIVATE axiom_core)
    target_link_options(test_rolling_resident_fold PRIVATE "-Wl,--wrap=fsync"
        "-Wl,--wrap=_ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code")
    add_test(NAME rolling_resident_fold COMMAND test_rolling_resident_fold)
    set_tests_properties(rolling_resident_fold PROPERTIES TIMEOUT 120)

    add_executable(test_rolling_sizing tests/test_rolling_sizing.cpp)
    target_link_libraries(test_rolling_sizing PRIVATE axiom_core)
    target_link_options(test_rolling_sizing PRIVATE "-Wl,--wrap=fsync"
        "-Wl,--wrap=_ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code")
    add_test(NAME rolling_sizing COMMAND test_rolling_sizing)
    add_test(NAME rolling_sizing_crash COMMAND test_rolling_sizing --crash)
    add_test(NAME rolling_size_distance COMMAND test_rolling_sizing --size-distance)
    # Its compaction-outcome checks depend on scheduling timing and fail under
    # parallel test load (passes alone: devops_checklist "rolling_sizing is
    # sensitive to parallel load ... isolate it in its own serial job").
    # RUN_SERIAL runs it with no other test; it must still pass.
    set_tests_properties(rolling_sizing PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    set_tests_properties(rolling_sizing_crash PROPERTIES TIMEOUT 180)
    set_tests_properties(rolling_size_distance PROPERTIES TIMEOUT 180)
    add_test(NAME rolling_bottom_sibling_growth COMMAND test_rolling_sizing --bottom-sibling)
    add_test(NAME rolling_bottom_sibling_crash COMMAND test_rolling_sizing --bottom-sibling-crash)
    set_tests_properties(rolling_bottom_sibling_growth rolling_bottom_sibling_crash
        PROPERTIES TIMEOUT 180)
    add_executable(test_grouped_scan_fold tests/test_grouped_scan_fold.cpp)
    target_link_libraries(test_grouped_scan_fold PRIVATE axiom_core)
    target_link_options(test_grouped_scan_fold PRIVATE "-Wl,--wrap=fsync"
        "-Wl,--wrap=pthread_setname_np"
        "-Wl,--wrap=_ZNSt18condition_variable10notify_allEv"
        "-Wl,--wrap=_ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code")
    add_test(NAME compaction_admission COMMAND test_grouped_scan_fold --admission)
    set_tests_properties(compaction_admission PROPERTIES TIMEOUT 180)
    add_test(NAME grouped_scan_fold COMMAND test_grouped_scan_fold)
    set_tests_properties(grouped_scan_fold PROPERTIES TIMEOUT 180)
    add_test(NAME grouped_scan_promotion COMMAND test_grouped_scan_fold --promotion)
    set_tests_properties(grouped_scan_promotion PROPERTIES TIMEOUT 180)
    add_test(NAME sibling_scan_fold COMMAND test_grouped_scan_fold --siblings)
    set_tests_properties(sibling_scan_fold PROPERTIES TIMEOUT 180)
    add_test(NAME close_optional_compaction COMMAND test_grouped_scan_fold --close)
    set_tests_properties(close_optional_compaction PROPERTIES TIMEOUT 180)

    add_executable(test_upper_cohort_fusion tests/test_upper_cohort_fusion.cpp)
    target_link_libraries(test_upper_cohort_fusion PRIVATE axiom_core)
    add_test(NAME upper_cohort_fusion COMMAND test_upper_cohort_fusion)
    set_tests_properties(upper_cohort_fusion PROPERTIES TIMEOUT 120)
    add_test(NAME exact_cohort_carry COMMAND test_upper_cohort_fusion --exact-carry)
    set_tests_properties(exact_cohort_carry PROPERTIES TIMEOUT 120)

    add_executable(test_preterminal_fold_policy tests/test_preterminal_fold_policy.cpp)
    target_include_directories(test_preterminal_fold_policy PRIVATE include)
    add_test(NAME preterminal_fold_policy COMMAND test_preterminal_fold_policy)
    set_tests_properties(preterminal_fold_policy PROPERTIES TIMEOUT 30)

    add_executable(test_scan_fold_policy tests/test_scan_fold_policy.cpp)
    target_include_directories(test_scan_fold_policy PRIVATE include)
    add_test(NAME scan_fold_policy COMMAND test_scan_fold_policy)
    set_tests_properties(scan_fold_policy PROPERTIES TIMEOUT 30)

    add_executable(test_scan_fold_accounting tests/test_scan_fold_accounting.cpp)
    target_link_libraries(test_scan_fold_accounting PRIVATE axiom_core)
    add_test(NAME scan_fold_accounting COMMAND test_scan_fold_accounting)
    add_executable(test_optional_compaction_io tests/test_optional_compaction_io.cpp)
    target_link_libraries(test_optional_compaction_io PRIVATE axiom_core)
    add_test(NAME optional_compaction_io COMMAND test_optional_compaction_io)
    set_tests_properties(optional_compaction_io PROPERTIES TIMEOUT 30)
    add_executable(test_optional_compaction_modes tests/test_optional_compaction_modes.cpp)
    target_link_libraries(test_optional_compaction_modes PRIVATE axiom_core)
    add_test(NAME optional_compaction_modes COMMAND test_optional_compaction_modes)
    set_tests_properties(optional_compaction_modes PROPERTIES TIMEOUT 120)
    set_tests_properties(scan_fold_accounting PROPERTIES TIMEOUT 60)

    add_executable(test_preterminal_fold tests/test_preterminal_fold.cpp)
    target_link_libraries(test_preterminal_fold PRIVATE axiom_core)
    add_test(NAME preterminal_fold COMMAND test_preterminal_fold)
    set_tests_properties(preterminal_fold PROPERTIES TIMEOUT 180)

    add_executable(test_young_run_fold tests/test_young_run_fold.cpp)
    target_link_libraries(test_young_run_fold PRIVATE axiom_core)
    target_link_options(test_young_run_fold PRIVATE "-Wl,--wrap=fsync"
        "-Wl,--wrap=_ZNSt10filesystem6removeERKNS_7__cxx114pathERSt10error_code")
    add_test(NAME young_run_fold COMMAND test_young_run_fold)
    set_tests_properties(young_run_fold PROPERTIES TIMEOUT 180)

    add_executable(test_file_number_allocator tests/test_file_number_allocator.cpp)
    target_link_libraries(test_file_number_allocator PRIVATE axiom_core)
    target_link_options(test_file_number_allocator PRIVATE "-Wl,--wrap=fsync")
    add_test(NAME file_number_allocator COMMAND test_file_number_allocator)
    set_tests_properties(file_number_allocator PROPERTIES TIMEOUT 60)

    add_executable(test_file_number_failure tests/test_file_number_failure.cpp)
    target_link_libraries(test_file_number_failure PRIVATE axiom_core)
    target_link_options(test_file_number_failure PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=rename")
    add_test(NAME file_number_failure COMMAND test_file_number_failure)
    set_tests_properties(file_number_failure PROPERTIES TIMEOUT 120)

    add_executable(test_database_file_identity tests/test_database_file_identity.cpp)
    target_link_libraries(test_database_file_identity PRIVATE axiom_core)
    add_test(NAME database_file_identity COMMAND test_database_file_identity)
    set_tests_properties(database_file_identity PROPERTIES TIMEOUT 120)

    add_executable(test_physical_run_lifetime tests/test_physical_run_lifetime.cpp)
    target_link_libraries(test_physical_run_lifetime PRIVATE axiom_core)
    add_test(NAME physical_run_lifetime COMMAND test_physical_run_lifetime)
    set_tests_properties(physical_run_lifetime PROPERTIES TIMEOUT 60)

    add_executable(test_database_file_lifetime tests/test_database_file_lifetime.cpp)
    target_link_libraries(test_database_file_lifetime PRIVATE axiom_core)
    add_test(NAME database_file_lifetime COMMAND test_database_file_lifetime)
    set_tests_properties(database_file_lifetime PROPERTIES TIMEOUT 120)

    add_executable(test_run_generation tests/test_run_generation.cpp)
    target_link_libraries(test_run_generation PRIVATE axiom_core)
    add_test(NAME run_generation COMMAND test_run_generation)
    set_tests_properties(run_generation PROPERTIES TIMEOUT 30)

    add_executable(test_exact_carry_lookahead tests/test_exact_carry_lookahead.cpp)
    target_link_libraries(test_exact_carry_lookahead PRIVATE axiom_core)
    add_test(NAME exact_carry_lookahead COMMAND test_exact_carry_lookahead)
    set_tests_properties(exact_carry_lookahead PROPERTIES TIMEOUT 120)

    add_executable(test_weighted_reader_buffers tests/test_weighted_reader_buffers.cpp)
    target_include_directories(test_weighted_reader_buffers PRIVATE include)
    add_test(NAME weighted_reader_buffers COMMAND test_weighted_reader_buffers)
    set_tests_properties(weighted_reader_buffers PROPERTIES TIMEOUT 30)

    add_executable(test_memtable_budget
        tests/test_memtable_budget.cpp
    )
    target_link_libraries(test_memtable_budget PRIVATE axiom_core)
    add_test(NAME memtable_budget COMMAND test_memtable_budget)
    set_tests_properties(memtable_budget PROPERTIES TIMEOUT 10)

    add_executable(test_memtable_slot_storage tests/test_memtable_slot_storage.cpp)
    target_link_libraries(test_memtable_slot_storage PRIVATE axiom_core)
    target_link_options(test_memtable_slot_storage PRIVATE -Wl,--wrap=mmap -Wl,--wrap=munmap)
    add_test(NAME memtable_slot_storage COMMAND test_memtable_slot_storage)
    set_tests_properties(memtable_slot_storage PROPERTIES TIMEOUT 30)

    add_executable(test_byte_key_order tests/test_byte_key_order.cpp)
    target_include_directories(test_byte_key_order PRIVATE include)
    add_test(NAME byte_key_order COMMAND test_byte_key_order)
    set_tests_properties(byte_key_order PROPERTIES TIMEOUT 60)

    add_executable(bench_byte_key_order EXCLUDE_FROM_ALL bench/bench_byte_key_order.cpp)
    target_include_directories(bench_byte_key_order PRIVATE include)

    add_executable(test_merge_key_prefix tests/test_merge_key_prefix.cpp)
    target_link_libraries(test_merge_key_prefix PRIVATE axiom_core)
    add_test(NAME merge_key_prefix COMMAND test_merge_key_prefix)
    set_tests_properties(merge_key_prefix PROPERTIES TIMEOUT 120)

    add_executable(test_memtable_shard_leases
        tests/test_memtable_shard_leases.cpp
    )
    target_link_libraries(test_memtable_shard_leases PRIVATE axiom_core)
    add_test(NAME memtable_shard_leases COMMAND test_memtable_shard_leases)
    set_tests_properties(memtable_shard_leases PROPERTIES TIMEOUT 10)

    add_executable(test_wal_serialization
        tests/test_wal_serialization.cpp
    )
    target_link_libraries(test_wal_serialization PRIVATE axiom_core)
    add_test(NAME wal_serialization COMMAND test_wal_serialization)
    add_test(NAME wal_serialization_pool COMMAND test_wal_serialization --pool)

    add_executable(test_wal_write_pipeline tests/test_wal_write_pipeline.cpp)
    target_link_libraries(test_wal_write_pipeline PRIVATE axiom_core)
    target_link_options(test_wal_write_pipeline PRIVATE
        "-Wl,--wrap=pwrite" "-Wl,--wrap=fdatasync")
    add_test(NAME wal_write_pipeline COMMAND test_wal_write_pipeline)
    set_tests_properties(wal_write_pipeline PROPERTIES TIMEOUT 120)

    add_executable(test_write_pace_sleep tests/test_write_pace_sleep.cpp)
    target_link_libraries(test_write_pace_sleep PRIVATE axiom_core)
    add_test(NAME write_pace_sleep COMMAND test_write_pace_sleep)

    add_executable(test_batched_write_pacer tests/test_batched_write_pacer.cpp)
    target_include_directories(test_batched_write_pacer PRIVATE include)
    target_link_libraries(test_batched_write_pacer PRIVATE pthread)
    add_test(NAME batched_write_pacer COMMAND test_batched_write_pacer)
    set_tests_properties(batched_write_pacer PROPERTIES TIMEOUT 30)

    add_executable(test_flush_service_rate tests/test_flush_service_rate.cpp)
    target_include_directories(test_flush_service_rate PRIVATE include)
    add_test(NAME flush_service_rate COMMAND test_flush_service_rate)
    set_tests_properties(wal_serialization PROPERTIES TIMEOUT 10)

    add_executable(test_wal_async_sync
        tests/test_wal_async_sync.cpp
    )
    target_link_libraries(test_wal_async_sync PRIVATE axiom_core)
    add_test(NAME wal_async_sync COMMAND test_wal_async_sync)
    add_test(NAME wal_async_sync_pool COMMAND test_wal_async_sync --pool)

    add_executable(test_wal_pipeline_handoff tests/test_wal_pipeline_handoff.cpp)
    target_link_libraries(test_wal_pipeline_handoff PRIVATE axiom_core)
    add_test(NAME wal_pipeline_handoff COMMAND test_wal_pipeline_handoff)
    set_tests_properties(wal_pipeline_handoff PROPERTIES TIMEOUT 300)
    set_tests_properties(wal_async_sync PROPERTIES TIMEOUT 30)

    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_executable(test_fused_l0_promotion
    #     tests/test_fused_l0_promotion.cpp
    # )
    # target_link_libraries(test_fused_l0_promotion PRIVATE axiom_core)
    # add_test(NAME fused_l0_promotion COMMAND test_fused_l0_promotion)
    # set_tests_properties(fused_l0_promotion PROPERTIES TIMEOUT 60)

    add_executable(test_coalesced_l0_flush
        tests/test_coalesced_l0_flush.cpp
    )
    target_link_libraries(test_coalesced_l0_flush PRIVATE axiom_core)
    add_test(NAME coalesced_l0_flush COMMAND test_coalesced_l0_flush)

    add_executable(test_recovered_l0_cohorts tests/test_recovered_l0_cohorts.cpp)
    target_link_libraries(test_recovered_l0_cohorts PRIVATE axiom_core)
    add_test(NAME recovered_l0_cohorts COMMAND test_recovered_l0_cohorts)
    set_tests_properties(recovered_l0_cohorts PROPERTIES TIMEOUT 30)

    add_executable(test_compaction_reader_lifetime
        tests/test_compaction_reader_lifetime.cpp
    )
    target_link_libraries(test_compaction_reader_lifetime PRIVATE axiom_core)
    add_test(NAME compaction_reader_lifetime
             COMMAND test_compaction_reader_lifetime)
    set_tests_properties(compaction_reader_lifetime PROPERTIES TIMEOUT 120)

    add_executable(test_workload_d_visibility
        tests/test_workload_d_visibility.cpp
    )
    target_link_libraries(test_workload_d_visibility PRIVATE axiom_core)
    add_test(NAME workload_d_visibility COMMAND test_workload_d_visibility)
    set_tests_properties(workload_d_visibility PROPERTIES TIMEOUT 120)

    add_executable(test_bottom_epoch_crash_recovery
        tests/test_bottom_epoch_crash_recovery.cpp
    )
    target_link_libraries(test_bottom_epoch_crash_recovery PRIVATE axiom_core)
    add_test(NAME bottom_epoch_crash_recovery
             COMMAND test_bottom_epoch_crash_recovery)
    set_tests_properties(bottom_epoch_crash_recovery PROPERTIES TIMEOUT 180)
    add_test(NAME streaming_route_crash_recovery
             COMMAND test_bottom_epoch_crash_recovery --streaming)
    set_tests_properties(streaming_route_crash_recovery PROPERTIES TIMEOUT 180)
    add_test(NAME streaming_route_finish_crash_recovery
             COMMAND test_bottom_epoch_crash_recovery --streaming-finish)
    set_tests_properties(streaming_route_finish_crash_recovery PROPERTIES TIMEOUT 180)
    add_test(NAME rolling_streaming_crash_recovery
             COMMAND test_bottom_epoch_crash_recovery --rolling-streaming)
    add_test(NAME rolling_finish_crash_recovery
             COMMAND test_bottom_epoch_crash_recovery --rolling-finish)
    set_tests_properties(rolling_streaming_crash_recovery rolling_finish_crash_recovery
                         PROPERTIES TIMEOUT 180)

    add_executable(test_streaming_route_journal tests/test_streaming_route_journal.cpp)
    target_link_libraries(test_streaming_route_journal PRIVATE axiom_core)
    add_test(NAME streaming_route_journal COMMAND test_streaming_route_journal)
    add_executable(test_streaming_route_journal_overlap tests/test_streaming_route_journal_overlap.cpp)
    target_link_libraries(test_streaming_route_journal_overlap PRIVATE axiom_core)
    target_link_options(test_streaming_route_journal_overlap PRIVATE "-Wl,--wrap=pwrite")
    add_test(NAME streaming_route_journal_overlap COMMAND test_streaming_route_journal_overlap)
    set_tests_properties(streaming_route_journal_overlap PROPERTIES TIMEOUT 60)
    add_executable(test_streaming_route_admission tests/test_streaming_route_admission.cpp)
    target_include_directories(test_streaming_route_admission PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME streaming_route_admission COMMAND test_streaming_route_admission)

    add_executable(test_coalesced_publication tests/test_coalesced_publication.cpp)
    target_include_directories(test_coalesced_publication PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(test_coalesced_publication PRIVATE pthread)
    add_test(NAME coalesced_publication COMMAND test_coalesced_publication)
    set_tests_properties(coalesced_publication PROPERTIES TIMEOUT 30)
    add_executable(test_streaming_route_batch_reader tests/test_streaming_route_batch_reader.cpp)
    target_link_libraries(test_streaming_route_batch_reader PRIVATE axiom_core)
    add_test(NAME streaming_route_batch_reader COMMAND test_streaming_route_batch_reader)
    set_tests_properties(streaming_route_batch_reader PROPERTIES TIMEOUT 30)
    add_executable(test_packed_route_bits tests/test_packed_route_bits.cpp)
    target_include_directories(test_packed_route_bits PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME packed_route_bits COMMAND test_packed_route_bits)
    add_executable(test_packed_route_insert tests/test_packed_route_insert.cpp)
    target_include_directories(test_packed_route_insert PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME packed_route_insert COMMAND test_packed_route_insert)
    add_executable(test_packed_route_stream tests/test_packed_route_stream.cpp)
    target_include_directories(test_packed_route_stream PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME packed_route_stream COMMAND test_packed_route_stream)
    add_executable(test_trl_inplace_insert tests/test_trl_inplace_insert.cpp)
    target_link_libraries(test_trl_inplace_insert PRIVATE axiom_core)
    add_test(NAME trl_inplace_insert COMMAND test_trl_inplace_insert)
    set_tests_properties(trl_inplace_insert PROPERTIES TIMEOUT 60)
    add_executable(test_trl_packed_retire tests/test_trl_packed_retire.cpp)
    target_link_libraries(test_trl_packed_retire PRIVATE axiom_core)
    add_test(NAME trl_packed_retire COMMAND test_trl_packed_retire)
    add_test(NAME trl_packed_retire_no_shrink COMMAND test_trl_packed_retire --no-shrink)
    set_tests_properties(trl_packed_retire trl_packed_retire_no_shrink PROPERTIES TIMEOUT 60)
    set_tests_properties(trl_packed_retire_no_shrink PROPERTIES ENVIRONMENT "AXIOM_NO_SHRINK=1")
    add_executable(test_merge_cursor_tournament tests/test_merge_cursor_tournament.cpp)
    target_include_directories(test_merge_cursor_tournament PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_test(NAME merge_cursor_tournament COMMAND test_merge_cursor_tournament)
    set_tests_properties(streaming_route_journal PROPERTIES TIMEOUT 30)

    add_executable(test_page_cache tests/test_page_cache.cpp)
    target_include_directories(test_page_cache PRIVATE include)
    target_link_libraries(test_page_cache PRIVATE pthread)
    add_test(NAME page_cache COMMAND test_page_cache)
    set_tests_properties(page_cache PROPERTIES TIMEOUT 60)

    add_executable(test_shared_page_cache tests/test_shared_page_cache.cpp)
    target_include_directories(test_shared_page_cache PRIVATE include)
    target_link_libraries(test_shared_page_cache PRIVATE pthread)
    target_link_options(test_shared_page_cache PRIVATE "-Wl,--wrap=madvise")
    add_test(NAME shared_page_cache COMMAND test_shared_page_cache)
    set_tests_properties(shared_page_cache PROPERTIES TIMEOUT 60)

    add_executable(test_cache_close_failure tests/test_cache_close_failure.cpp)
    target_link_libraries(test_cache_close_failure PRIVATE axiom_core ${CMAKE_DL_LIBS})
    target_link_options(test_cache_close_failure PRIVATE
        "-Wl,--wrap=madvise"
        "-Wl,--wrap=munmap"
        "-Wl,--wrap=write"
        "-Wl,--wrap=pwrite"
        "-Wl,--wrap=pread"
        "-Wl,--wrap=_ZN5axiom8Database19StopPageCacheThreadEv"
        "-Wl,--export-dynamic-symbol=pthread_create"
        "-Wl,--export-dynamic-symbol=pthread_join")
    add_test(NAME cache_close_failure COMMAND test_cache_close_failure)
    set_tests_properties(cache_close_failure PROPERTIES TIMEOUT 150)
    add_executable(test_shared_pipeline_cache tests/test_shared_pipeline_cache.cpp)
    target_link_libraries(test_shared_pipeline_cache PRIVATE axiom_core)
    add_test(NAME shared_pipeline_cache COMMAND test_shared_pipeline_cache)
    add_test(NAME shared_pipeline_cache_wal COMMAND test_shared_pipeline_cache --wal)
    add_test(NAME shared_pipeline_cache_coflush COMMAND test_shared_pipeline_cache --coflush)
    # FUSED-L0-DISABLED (2026-11-03): fused L0 promotion is commented out; its variants are not registered.
    # add_test(NAME shared_pipeline_cache_fused COMMAND test_shared_pipeline_cache --fused --wal)
    add_test(NAME shared_pipeline_cache_idle_crash COMMAND test_shared_pipeline_cache --crash-idle)
    add_test(NAME shared_pipeline_cache_idle_crash_wal COMMAND test_shared_pipeline_cache --crash-idle --wal)
    add_test(NAME shared_pipeline_cache_retain COMMAND test_shared_pipeline_cache --retain-tail)
    add_test(NAME shared_pipeline_cache_retain_wal COMMAND test_shared_pipeline_cache --retain-tail --wal)
    add_test(NAME shared_pipeline_cache_retain_coflush COMMAND test_shared_pipeline_cache --retain-tail --coflush)
    # add_test(NAME shared_pipeline_cache_retain_fused COMMAND test_shared_pipeline_cache --retain-tail --fused --wal)
    set_tests_properties(shared_pipeline_cache shared_pipeline_cache_wal
        shared_pipeline_cache_coflush
        shared_pipeline_cache_idle_crash shared_pipeline_cache_idle_crash_wal PROPERTIES TIMEOUT 120)

    add_executable(test_fd_cache_epoch
        tests/test_fd_cache_epoch.cpp
    )
    target_link_libraries(test_fd_cache_epoch PRIVATE axiom_core)
    add_test(NAME fd_cache_epoch COMMAND test_fd_cache_epoch)

    add_executable(test_compaction_executor
        tests/test_compaction_executor.cpp
    )
    target_link_libraries(test_compaction_executor PRIVATE axiom_core)
    add_test(NAME compaction_executor COMMAND test_compaction_executor)
    add_executable(test_compaction_dispatch_failure tests/test_compaction_dispatch_failure.cpp)
    target_link_libraries(test_compaction_dispatch_failure PRIVATE axiom_core)
    target_link_options(test_compaction_dispatch_failure PRIVATE "-Wl,--wrap=_Znwm")
    add_test(NAME compaction_dispatch_failure COMMAND test_compaction_dispatch_failure)
    set_tests_properties(compaction_dispatch_failure PROPERTIES TIMEOUT 90)

    add_executable(test_staging_migration_progress tests/test_staging_migration_progress.cpp)
    target_link_libraries(test_staging_migration_progress PRIVATE axiom_core)
    add_test(NAME staging_migration_progress COMMAND test_staging_migration_progress)
    set_tests_properties(staging_migration_progress PROPERTIES TIMEOUT 30)

    add_executable(test_compaction_read_pipeline
        tests/test_compaction_read_pipeline.cpp
    )
    target_link_libraries(test_compaction_read_pipeline PRIVATE axiom_core)
    add_test(NAME compaction_read_pipeline COMMAND test_compaction_read_pipeline)
    set_tests_properties(compaction_read_pipeline PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(test_compaction_route_pipeline
        tests/test_compaction_route_pipeline.cpp
    )
    target_link_libraries(test_compaction_route_pipeline PRIVATE axiom_core)
    add_test(NAME compaction_route_pipeline
             COMMAND test_compaction_route_pipeline)
    add_executable(test_route_cooperative_dispatch_failure
        tests/test_route_cooperative_dispatch_failure.cpp)
    target_link_libraries(test_route_cooperative_dispatch_failure PRIVATE axiom_core)
    target_link_options(test_route_cooperative_dispatch_failure PRIVATE "-Wl,--wrap=_Znwm")
    add_test(NAME route_cooperative_dispatch_failure
             COMMAND test_route_cooperative_dispatch_failure)
    set_tests_properties(route_cooperative_dispatch_failure PROPERTIES TIMEOUT 90)

    add_executable(test_inline_route_journal
        tests/test_inline_route_journal.cpp)
    target_link_libraries(test_inline_route_journal PRIVATE axiom_core)
    add_test(NAME inline_route_journal COMMAND test_inline_route_journal)
    set_tests_properties(inline_route_journal PROPERTIES TIMEOUT 30)

    add_executable(test_io_scheduler_work_conserving
        tests/test_io_scheduler_work_conserving.cpp
    )
    target_link_libraries(test_io_scheduler_work_conserving PRIVATE axiom_core)
    add_test(NAME io_scheduler_work_conserving
             COMMAND test_io_scheduler_work_conserving)

    add_executable(test_io_scheduler_pressure
        tests/test_io_scheduler_pressure.cpp
    )
    target_link_libraries(test_io_scheduler_pressure PRIVATE axiom_core)
    add_test(NAME io_scheduler_pressure COMMAND test_io_scheduler_pressure)

    add_executable(test_io_scheduler_no_rejection
        tests/test_io_scheduler_no_rejection.cpp
    )
    target_link_libraries(test_io_scheduler_no_rejection PRIVATE axiom_core)
    add_test(NAME io_scheduler_no_rejection
             COMMAND test_io_scheduler_no_rejection)

    add_executable(test_io_scheduler_adaptive
        tests/test_io_scheduler_adaptive.cpp
    )
    target_link_libraries(test_io_scheduler_adaptive PRIVATE axiom_core)
    add_test(NAME io_scheduler_adaptive COMMAND test_io_scheduler_adaptive)

    add_executable(test_hazard_slot_domain
        tests/test_hazard_slot_domain.cpp
    )
    target_link_libraries(test_hazard_slot_domain PRIVATE axiom_core)
    add_test(NAME hazard_slot_domain COMMAND test_hazard_slot_domain)
    set_tests_properties(hazard_slot_domain PROPERTIES TIMEOUT 30)
    add_executable(test_hazard_snapshot tests/test_hazard_snapshot.cpp)
    target_link_libraries(test_hazard_snapshot PRIVATE axiom_core)
    add_test(NAME hazard_snapshot COMMAND test_hazard_snapshot)
    add_executable(test_readable_memory tests/test_readable_memory.cpp)
    target_link_libraries(test_readable_memory PRIVATE axiom_core)
    add_test(NAME readable_memory COMMAND test_readable_memory)
    set_tests_properties(readable_memory PROPERTIES TIMEOUT 60)
    set_tests_properties(hazard_snapshot PROPERTIES TIMEOUT 30)

    add_executable(test_database_scan
        tests/test_database_scan.cpp
    )
    target_link_libraries(test_database_scan PRIVATE axiom_core)
    add_test(NAME database_scan COMMAND test_database_scan)
    add_test(NAME database_scan_small_cache COMMAND test_database_scan --check-small-cache)
    add_test(NAME database_scan_cached_descriptor COMMAND test_database_scan --check-cached-scan-descriptor)
    set_tests_properties(database_scan_cached_descriptor PROPERTIES TIMEOUT 120)
    set_tests_properties(database_scan_small_cache PROPERTIES TIMEOUT 180)
    add_test(NAME pending_compaction_recency
             COMMAND test_database_scan --check-pending-recency)
    add_test(NAME database_scan_feedback
             COMMAND test_database_scan --check-scan-feedback)
    set_tests_properties(database_scan_feedback PROPERTIES TIMEOUT 120)
    add_test(NAME database_scan_limit
             COMMAND test_database_scan --check-scan-limit)
    set_tests_properties(database_scan_limit PROPERTIES TIMEOUT 120)
    add_test(NAME database_scan_coverage
             COMMAND test_database_scan --check-scan-coverage)
    set_tests_properties(database_scan_coverage PROPERTIES TIMEOUT 120)
    add_test(NAME database_scan_compacted_deletion_coverage
             COMMAND test_database_scan --check-compacted-deletion-coverage)
    set_tests_properties(database_scan_compacted_deletion_coverage PROPERTIES TIMEOUT 120)
    add_test(NAME database_seal_scan_coverage
             COMMAND test_database_scan --check-seal-scan-coverage)
    set_tests_properties(database_seal_scan_coverage PROPERTIES TIMEOUT 120)
    add_test(NAME database_scan_unpublished_gap
             COMMAND test_database_scan --check-scan-unpublished-gap)
    set_tests_properties(database_scan_unpublished_gap PROPERTIES TIMEOUT 120)
    add_test(NAME database_scan_gap_continuation
             COMMAND test_database_scan --check-scan-gap-continuation)
    set_tests_properties(database_scan_gap_continuation PROPERTIES TIMEOUT 120)
    add_executable(test_idle_fold tests/test_idle_fold.cpp)
    target_link_libraries(test_idle_fold PRIVATE axiom_core)
    add_test(NAME idle_fold COMMAND test_idle_fold)
    add_executable(test_uring_eintr tests/test_uring_eintr.cpp)
    target_link_libraries(test_uring_eintr PRIVATE axiom_core)
    add_test(NAME uring_eintr COMMAND test_uring_eintr)
    add_executable(test_uring_group_completion tests/test_uring_group_completion.cpp)
    target_link_libraries(test_uring_group_completion PRIVATE axiom_core)
    target_link_options(test_uring_group_completion PRIVATE "-Wl,--wrap=io_uring_submit_and_wait")
    add_test(NAME uring_group_completion COMMAND test_uring_group_completion)
    set_tests_properties(uring_group_completion PROPERTIES TIMEOUT 30)
    add_test(NAME uring_group_completion_fallback COMMAND test_uring_group_completion)
    set_tests_properties(uring_group_completion_fallback PROPERTIES
        ENVIRONMENT "AXIOM_SCAN_URING=0" TIMEOUT 30)
    add_executable(test_uring_overlap tests/test_uring_overlap.cpp)
    target_link_libraries(test_uring_overlap PRIVATE axiom_core)
    add_test(NAME uring_overlap COMMAND test_uring_overlap)
    set_tests_properties(uring_overlap PROPERTIES TIMEOUT 30)
    add_test(NAME uring_overlap_fallback COMMAND test_uring_overlap)
    set_tests_properties(uring_overlap_fallback PROPERTIES
        ENVIRONMENT "AXIOM_SCAN_URING=0" TIMEOUT 30)
    add_executable(test_io_scheduler_units tests/test_io_scheduler_units.cpp)
    target_link_libraries(test_io_scheduler_units PRIVATE axiom_core)
    add_test(NAME io_scheduler_units COMMAND test_io_scheduler_units)
    add_executable(test_io_scheduler_latency tests/test_io_scheduler_latency.cpp)
    target_link_libraries(test_io_scheduler_latency PRIVATE axiom_core)
    add_test(NAME io_scheduler_latency COMMAND test_io_scheduler_latency)
    add_executable(test_io_scheduler_outstanding tests/test_io_scheduler_outstanding.cpp)
    target_link_libraries(test_io_scheduler_outstanding PRIVATE axiom_core)
    add_test(NAME io_scheduler_outstanding COMMAND test_io_scheduler_outstanding)
    set_tests_properties(io_scheduler_outstanding PROPERTIES TIMEOUT 30)
    set_tests_properties(idle_fold PROPERTIES TIMEOUT 300)
    set_tests_properties(database_scan PROPERTIES TIMEOUT 120)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND CMAKE_CXX_FLAGS MATCHES "fsanitize=address")
        # The complete replay/model matrix passed alone in 165.61s under its
        # existing 180s deadline after timing out beside seven ASan tests.
        # Preserve the full workload and deadline; schedule it in isolation.
        set_tests_properties(replay_bulk PROPERTIES RUN_SERIAL TRUE)
        # These complete the full scan matrix / 12M-key recovery verification.
        # Measured Debug ASan+UBSan times: 138s and 325s respectively. Retain the
        # tests' internal fault-window and shutdown deadlines and all assertions.
        set_tests_properties(database_scan PROPERTIES TIMEOUT 600)
        # Full resident-growth/model/reopen matrix; each wait retains its own
        # deadline. The successful Release matrix alone takes about 115s.
        set_tests_properties(rolling_sizing PROPERTIES TIMEOUT 600)
        set_tests_properties(database_io_close_compaction_active_routes
            database_close_compaction_active_routes PROPERTIES TIMEOUT 1200)
    endif()
    if(CMAKE_CXX_FLAGS MATCHES "fsanitize=thread")
        # ThreadSanitizer tier only. One transaction-lock-manager request locks
        # every hash chain it touches, in sorted order; a request covering more
        # than 128 chains holds more than 128 mutexes at once (the lock manager
        # test, and relational commits through Transaction::Commit). TSan's
        # lock-order tracker has a fixed 128-lock limit: past it TSan fails an
        # internal CHECK (sanitizer_deadlock_detector.h:67, DeadlockDetectorTLS::
        # addLock) and then deadlocks on its own locks. Race detection stays on.
        set_tests_properties(transaction_lock_manager
            relational_layer relational_layer_wal_off
            relational_layer_streaming relational_layer_wal_off_streaming PROPERTIES
            ENVIRONMENT_MODIFICATION "TSAN_OPTIONS=string_append: detect_deadlocks=0")
        # caller_slack spins 50 ms of wall time and requires 40-70 ms of its own
        # thread CPU; beside seven TSan tests it can be preempted below 40 ms
        # (failed in the 2026-11-04 tier, passed alone in 0.13 s). Run it alone.
        set_tests_properties(caller_slack PROPERTIES RUN_SERIAL TRUE)
        # Every explicit test timeout is scaled for TSan's slowdown; tests
        # keep their internal deadlines and assertions. 2026-11-04, two whole
        # TSan runs at -j8: the slowest passing test used 2.95x its timeout
        # (database_io_close_compaction_active_routes, 707 s of 240 s); 6 is
        # twice that, rounded up.
        set(AXIOM_TSAN_TIMEOUT_SCALE "6" CACHE STRING
            "Multiplier for test TIMEOUT properties in ThreadSanitizer builds")
        get_property(_axiom_tests DIRECTORY PROPERTY TESTS)
        foreach(_axiom_test IN LISTS _axiom_tests)
            get_test_property(${_axiom_test} TIMEOUT _axiom_timeout)
            if(_axiom_timeout)
                math(EXPR _axiom_timeout "${_axiom_timeout} * ${AXIOM_TSAN_TIMEOUT_SCALE}")
                set_tests_properties(${_axiom_test} PROPERTIES TIMEOUT ${_axiom_timeout})
            endif()
        endforeach()
    endif()
endif()

# TRLMap: slots per chunk = 2^N (default N=10 => 1024). Override: -DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=11
set(AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 "10" CACHE STRING "TRLMap: log2(slots per chunk)")
target_compile_definitions(axiom_core PUBLIC AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=${AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2})

# Allocator A/B: back TRLMap entries buffers with plain malloc instead of the
# Rinne pool (benchmarking only; TRLMap code identical, pins pass through).
option(AXIOM_TRLMAP_MALLOC_ENTRIES "TRLMap entries buffers via malloc (allocator A/B benchmark)" OFF)
if(AXIOM_TRLMAP_MALLOC_ENTRIES)
    target_compile_definitions(axiom_core PUBLIC AXIOM_TRLMAP_MALLOC_ENTRIES)
endif()
