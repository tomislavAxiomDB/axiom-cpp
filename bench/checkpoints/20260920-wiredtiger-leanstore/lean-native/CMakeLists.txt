cmake_minimum_required(VERSION 3.20)
project(leanstore_ycsb_qualification LANGUAGES C CXX)

# Build the pinned native storage engine, not its unrelated SQL/competitor
# benchmark frontends. No engine algorithms or shared YCSB core files change.
foreach(required LEANSTORE_SOURCE_ROOT YCSB_SOURCE_ROOT LEAN_DEPS_ROOT LEAN_SOURCE_DEPS_ROOT)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()
set(CMAKE_BUILD_TYPE Release)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
list(PREPEND CMAKE_PREFIX_PATH "${LEAN_DEPS_ROOT}/usr")
find_package(Threads REQUIRED)
find_package(TBB CONFIG REQUIRED)
find_package(gflags REQUIRED)
find_library(URING_LIBRARY uring REQUIRED)

# Use the archive's own bundled dependencies. libdl symbolization avoids an
# unpinned network fetch of libdwarf; stack capture remains enabled.
set(CPPTRACE_GET_SYMBOLS_WITH_LIBDL ON CACHE BOOL "" FORCE)
set(CPPTRACE_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
# Upstream's typefold/croaring CMake files consume this parent variable.
set(THIRD_PARTY_INCLUDE_DIR "${LEANSTORE_SOURCE_ROOT}/share_libs/include")
foreach(dependency cpptrace croaring typefold)
  add_subdirectory("${LEANSTORE_SOURCE_ROOT}/share_libs/${dependency}"
                   "bundled-${dependency}" EXCLUDE_FROM_ALL)
endforeach()
# typefold includes the engine's shared C++20 span/format row types. Upstream
# sets C++20 globally; keep it target-local here so the common harness stays17.
set_target_properties(typefold PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# Same upstream dependency releases, now immutable archived commits instead
# of build-time git-tag downloads. The build driver verifies both hashes.
add_subdirectory("${LEAN_SOURCE_DEPS_ROOT}/fmt-0c9fce2ffefecfdce794e1859584e25877b7b592"
                 pinned-fmt EXCLUDE_FROM_ALL)
add_subdirectory("${LEAN_SOURCE_DEPS_ROOT}/spdlog-8e5613379f5140fefb0b60412fbf1f5406e7c7f8"
                 pinned-spdlog EXCLUDE_FROM_ALL)

file(GLOB_RECURSE engine_sources CONFIGURE_DEPENDS "${LEANSTORE_SOURCE_ROOT}/src/*.cc")
add_library(leanstore_native STATIC ${engine_sources})
set_target_properties(leanstore_native PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(leanstore_native PUBLIC
  "${LEANSTORE_SOURCE_ROOT}/src/include"
  "${LEANSTORE_SOURCE_ROOT}/share_libs/include"
  "${LEAN_DEPS_ROOT}/usr/include")
target_compile_options(leanstore_native PRIVATE
  -Wall -Wextra -mavx2 -mcx16 -m64 -msse4 -msha
  -Wno-stringop-overflow -fasynchronous-unwind-tables)
target_link_libraries(leanstore_native PUBLIC Threads::Threads ${URING_LIBRARY}
  gflags TBB::tbb fmt croaring typefold spdlog atomic cpptrace::cpptrace)

add_subdirectory("${YCSB_SOURCE_ROOT}" frozen-harness)
# Preserve the frozen common harness's C++17 compiler mode. Only the engine
# binding needs C++20 for the upstream span-based API.
add_library(leanstore_binding OBJECT "${YCSB_SOURCE_ROOT}/leanstore/leanstore_db.cc")
set_target_properties(leanstore_binding PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(leanstore_binding PRIVATE "${YCSB_SOURCE_ROOT}")
target_compile_options(leanstore_binding PRIVATE -mavx2 -mcx16 -m64 -msse4 -msha)
target_link_libraries(leanstore_binding PRIVATE leanstore_native)
target_sources(ycsb PRIVATE $<TARGET_OBJECTS:leanstore_binding>)
target_link_libraries(ycsb PRIVATE leanstore_native)
set_target_properties(ycsb PROPERTIES
  BUILD_RPATH "${LEAN_DEPS_ROOT}/usr/lib/x86_64-linux-gnu")

add_executable(test_leanstore_runtime ../test_leanstore_runtime.cc
  "${YCSB_SOURCE_ROOT}/core/db_factory.cc" $<TARGET_OBJECTS:leanstore_binding>)
target_include_directories(test_leanstore_runtime PRIVATE "${YCSB_SOURCE_ROOT}")
target_link_libraries(test_leanstore_runtime PRIVATE leanstore_native)
set_target_properties(test_leanstore_runtime PROPERTIES CXX_STANDARD 20)
add_executable(test_leanstore_io ../test_leanstore_io.cc)
target_link_libraries(test_leanstore_io PRIVATE leanstore_native)
set_target_properties(test_leanstore_io PROPERTIES CXX_STANDARD 20)
