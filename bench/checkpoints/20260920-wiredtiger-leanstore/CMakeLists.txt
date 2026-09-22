cmake_minimum_required(VERSION 3.16)
project(wiredtiger_adapter_qualification LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(YCSB_SOURCE_ROOT "" CACHE PATH "Frozen YCSB source with the qualified adapter overlay")
set(WIREDTIGER_ROOT "" CACHE PATH "Private, pinned WiredTiger installation")
if(NOT EXISTS "${YCSB_SOURCE_ROOT}/core/ycsbc.cc")
  message(FATAL_ERROR "Set YCSB_SOURCE_ROOT to the frozen benchmark harness")
endif()
find_path(WIREDTIGER_INCLUDE wiredtiger.h PATHS "${WIREDTIGER_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
find_library(WIREDTIGER_LIBRARY wiredtiger PATHS "${WIREDTIGER_ROOT}/lib" "${WIREDTIGER_ROOT}/lib64" NO_DEFAULT_PATH REQUIRED)
find_package(Threads REQUIRED)
add_library(wt_test_binding STATIC
  "${YCSB_SOURCE_ROOT}/wiredtiger/wiredtiger_db.cc"
  "${YCSB_SOURCE_ROOT}/core/core_workload.cc"
  "${YCSB_SOURCE_ROOT}/core/acknowledged_counter_generator.cc"
  "${YCSB_SOURCE_ROOT}/core/db_factory.cc")
target_include_directories(wt_test_binding PUBLIC
  "${YCSB_SOURCE_ROOT}" "${YCSB_SOURCE_ROOT}/HdrHistogram_c/include" "${WIREDTIGER_INCLUDE}")
target_link_libraries(wt_test_binding PUBLIC "${WIREDTIGER_LIBRARY}" Threads::Threads)
add_executable(test_wiredtiger_update test_wiredtiger_update.cc)
target_link_libraries(test_wiredtiger_update PRIVATE wt_test_binding)
add_executable(test_wiredtiger_runtime test_wiredtiger_runtime.cc)
target_link_libraries(test_wiredtiger_runtime PRIVATE wt_test_binding)
enable_testing()
add_test(NAME wiredtiger_update_call_counts COMMAND test_wiredtiger_update)
