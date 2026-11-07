cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(axiom_parser_tests LANGUAGES CXX)
endif()
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Parser fuzz targets require Clang with the libFuzzer runtime")
endif()
get_filename_component(AXIOM_FUZZ_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(AXIOM_FUZZ_XXHASH_INCLUDE "${xxhash_SOURCE_DIR}" CACHE PATH "Directory containing the existing xxhash.h")
if(NOT EXISTS "${AXIOM_FUZZ_XXHASH_INCLUDE}/xxhash.h")
    message(FATAL_ERROR "Set AXIOM_FUZZ_XXHASH_INCLUDE to the project's pinned xxHash source")
endif()
# Compile the real parser implementations with coverage instrumentation. The
# production axiom_core archive and all benchmark flags remain untouched.
add_library(axiom_fuzz_parsers STATIC
    "${AXIOM_FUZZ_ROOT}/src/varint.cpp"
    "${AXIOM_FUZZ_ROOT}/src/write_batch.cpp"
    "${AXIOM_FUZZ_ROOT}/src/column_family_registry.cpp"
    "${AXIOM_FUZZ_ROOT}/src/range_tombstone_codec.cpp"
    "${AXIOM_FUZZ_ROOT}/src/heap_accounting.cpp"
    "${AXIOM_FUZZ_ROOT}/src/wal_frame.cpp"
    "${AXIOM_FUZZ_ROOT}/src/record_page.cpp")
target_include_directories(axiom_fuzz_parsers PUBLIC "${AXIOM_FUZZ_ROOT}/include" PRIVATE "${AXIOM_FUZZ_XXHASH_INCLUDE}")
target_compile_features(axiom_fuzz_parsers PUBLIC cxx_std_17)
target_compile_options(axiom_fuzz_parsers PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
foreach(parser varint record_header page_header write_batch wal_frame column_family_registry range_tombstone)
    add_executable(fuzz_${parser} "${CMAKE_CURRENT_LIST_DIR}/${parser}.cpp")
    target_link_libraries(fuzz_${parser} PRIVATE axiom_fuzz_parsers)
    target_compile_options(fuzz_${parser} PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
    target_link_options(fuzz_${parser} PRIVATE -fsanitize=fuzzer,address,undefined)
endforeach()
target_include_directories(fuzz_column_family_registry PRIVATE "${AXIOM_FUZZ_XXHASH_INCLUDE}")
target_include_directories(fuzz_range_tombstone PRIVATE "${AXIOM_FUZZ_XXHASH_INCLUDE}")

# The complete run reader uses the engine's filesystem and extent helpers.
# Instrument the parser itself; reuse the parent build's remaining engine code.
if(TARGET axiom_core)
    add_executable(verify_runmeta_corpus EXCLUDE_FROM_ALL verify_runmeta_corpus.cpp)
    target_link_libraries(verify_runmeta_corpus PRIVATE axiom_core)
    add_executable(fuzz_sst_record sst_record.cpp "${AXIOM_FUZZ_ROOT}/src/sorted_run_reader.cpp")
    target_link_libraries(fuzz_sst_record PRIVATE axiom_fuzz_parsers axiom_core)
    target_compile_options(fuzz_sst_record PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
    target_link_options(fuzz_sst_record PRIVATE -fsanitize=fuzzer,address,undefined)
    add_executable(fuzz_runmeta runmeta.cpp "${AXIOM_FUZZ_ROOT}/src/bucket_metadata.cpp")
    target_link_libraries(fuzz_runmeta PRIVATE axiom_fuzz_parsers axiom_core)
    target_compile_options(fuzz_runmeta PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
    target_link_options(fuzz_runmeta PRIVATE -fsanitize=fuzzer,address,undefined)
    add_executable(fuzz_api_model api_model.cpp)
    target_link_libraries(fuzz_api_model PRIVATE axiom_core)
    target_compile_options(fuzz_api_model PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
    target_link_options(fuzz_api_model PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

# The options reader also needs the pinned JSON headers. Existing standalone
# parser commands remain usable without enabling this additional target.
set(AXIOM_FUZZ_JSON_INCLUDE "${nlohmann_json_SOURCE_DIR}/include" CACHE PATH "Pinned nlohmann/json include directory")
if(EXISTS "${AXIOM_FUZZ_JSON_INCLUDE}/nlohmann/json.hpp")
    add_executable(fuzz_options_file options_file.cpp "${AXIOM_FUZZ_ROOT}/src/options_file.cpp")
    target_link_libraries(fuzz_options_file PRIVATE axiom_fuzz_parsers)
    target_include_directories(fuzz_options_file PRIVATE "${AXIOM_FUZZ_JSON_INCLUDE}" "${AXIOM_FUZZ_XXHASH_INCLUDE}")
    target_compile_options(fuzz_options_file PRIVATE -O1 -g -fno-omit-frame-pointer -fsanitize=fuzzer-no-link,address,undefined)
    target_link_options(fuzz_options_file PRIVATE -fsanitize=fuzzer,address,undefined)
endif()
