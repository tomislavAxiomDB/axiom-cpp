cmake_minimum_required(VERSION 3.16)
project(axiom-semantic-workloads LANGUAGES C CXX)

# Separate from the frozen YCSB harness. Inherit the engine's public compile
# definitions and dependencies instead of maintaining an adapter-specific ABI.
set(BUILD_TESTING OFF CACHE BOOL "Build engine tests" FORCE)
add_subdirectory(../.. engine EXCLUDE_FROM_ALL)
# Performance decisions use the ordinary uninstrumented engine. PUBLIC also
# keeps the workload's view of conditional inline methods ABI-consistent.
target_compile_definitions(axiom_core PUBLIC AXIOM_INSTRUMENT=0)
add_executable(axiom-queue-delete queue_delete.cpp)
target_compile_features(axiom-queue-delete PRIVATE cxx_std_17)
target_compile_options(axiom-queue-delete PRIVATE -Wall -Wextra -Wshadow
    -fno-omit-frame-pointer -march=native)
target_link_libraries(axiom-queue-delete PRIVATE axiom_core)

add_executable(axiom-batch-replace batch_write.cpp)
target_compile_features(axiom-batch-replace PRIVATE cxx_std_17)
target_compile_options(axiom-batch-replace PRIVATE -Wall -Wextra -Wshadow
    -fno-omit-frame-pointer -march=native)
target_link_libraries(axiom-batch-replace PRIVATE axiom_core)

add_executable(axiom-range-delete range_delete.cpp)
target_compile_features(axiom-range-delete PRIVATE cxx_std_17)
target_compile_options(axiom-range-delete PRIVATE -Wall -Wextra -Wshadow
    -fno-omit-frame-pointer -march=native)
target_link_libraries(axiom-range-delete PRIVATE axiom_core)

add_executable(axiom-snapshot-reads snapshot_reads.cpp)
target_compile_features(axiom-snapshot-reads PRIVATE cxx_std_17)
target_compile_options(axiom-snapshot-reads PRIVATE -Wall -Wextra -Wshadow
    -fno-omit-frame-pointer -march=native)
target_link_libraries(axiom-snapshot-reads PRIVATE axiom_core)

add_executable(test-concurrent-read-phase test_concurrent_read_phase.cpp)
target_compile_features(test-concurrent-read-phase PRIVATE cxx_std_17)
target_include_directories(test-concurrent-read-phase PRIVATE ../../include)
target_link_libraries(test-concurrent-read-phase PRIVATE nlohmann_json::nlohmann_json)

# Bounded read verification of an existing post-v2 snapshot workload database.
add_executable(axiom-snapshot-range-probe snapshot_range_probe.cpp)
target_compile_features(axiom-snapshot-range-probe PRIVATE cxx_std_17)
target_compile_options(axiom-snapshot-range-probe PRIVATE -Wall -Wextra -Wshadow
    -fno-omit-frame-pointer -march=native)
target_link_libraries(axiom-snapshot-range-probe PRIVATE axiom_core)

option(AXIOM_WORKLOADS_ROCKSDB "Build the shared semantic workload against RocksDB" OFF)
if(AXIOM_WORKLOADS_ROCKSDB)
    find_package(RocksDB CONFIG REQUIRED)
    add_executable(rocksdb-snapshot-reads snapshot_reads.cpp)
    target_compile_features(rocksdb-snapshot-reads PRIVATE cxx_std_17)
    target_compile_options(rocksdb-snapshot-reads PRIVATE -Wall -Wextra -Wshadow
        -fno-omit-frame-pointer -march=native)
    target_compile_definitions(rocksdb-snapshot-reads PRIVATE AXIOM_WORKLOAD_ROCKSDB=1)
    target_include_directories(rocksdb-snapshot-reads PRIVATE ../../include)
    target_link_libraries(rocksdb-snapshot-reads PRIVATE RocksDB::rocksdb nlohmann_json::nlohmann_json)
endif()
