cmake_minimum_required(VERSION 3.16)
project(axiom-relational-comparison LANGUAGES C CXX)

# Match the established native workload build: ordinary uninstrumented engine,
# with the same PUBLIC definition for conditional inline methods and its users.
set(BUILD_TESTING OFF CACHE BOOL "Build engine tests" FORCE)
set(AXIOM_BUILD_RELATIONAL_COMPARISON OFF CACHE BOOL "Root comparison target" FORCE)
add_subdirectory(../.. engine EXCLUDE_FROM_ALL)
target_compile_definitions(axiom_core PUBLIC AXIOM_INSTRUMENT=0)

find_path(AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR libpq-fe.h PATH_SUFFIXES postgresql REQUIRED)
find_library(AXIOM_RELATIONAL_POSTGRES_LIBRARY pq REQUIRED)
add_executable(order_comparison order_comparison.cpp)
target_compile_features(order_comparison PRIVATE cxx_std_17)
target_include_directories(order_comparison PRIVATE ${AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR})
target_link_libraries(order_comparison PRIVATE axiom_relational ${AXIOM_RELATIONAL_POSTGRES_LIBRARY})
include(myrocks.cmake)
include(sqlite.cmake)

add_executable(index_build_bench index_build_bench.cpp)
target_compile_features(index_build_bench PRIVATE cxx_std_17)
target_link_libraries(index_build_bench PRIVATE axiom_relational)

add_executable(test_relational_layer ../../tests/test_relational_layer.cpp)
target_compile_features(test_relational_layer PRIVATE cxx_std_17)
target_link_libraries(test_relational_layer PRIVATE axiom_relational)

add_executable(test_relational_order_fk_load ../../tests/test_relational_order_fk_load.cpp)
target_compile_features(test_relational_order_fk_load PRIVATE cxx_std_17)
target_link_libraries(test_relational_order_fk_load PRIVATE axiom_relational)
