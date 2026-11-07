# gRPC is optional and uses the qualified distro ABI plus a corrected C runtime.
# Keep its Abseil usage isolated
# from the engine's independently pinned Abseil headers and target namespace.
if(CMAKE_VERSION VERSION_LESS 3.24)
    message(FATAL_ERROR "AXIOM_BUILD_SERVER requires CMake >= 3.24 for LINK_ONLY compile-usage isolation")
endif()
cmake_policy(SET CMP0131 NEW)
find_package(PkgConfig REQUIRED)
pkg_check_modules(AXIOM_GRPCPP REQUIRED IMPORTED_TARGET grpc++>=1.51)
if(NOT AXIOM_GRPCPP_VERSION VERSION_EQUAL "1.51.1")
    message(FATAL_ERROR "The qualified server runtime requires gRPC++ 1.51.1; qualify a new dependency stack before upgrading")
endif()
set(AXIOM_GRPC_RUNTIME_ROOT "" CACHE PATH "Private prefix produced by server/deps/build_grpc_runtime.py")
if(NOT IS_ABSOLUTE "${AXIOM_GRPC_RUNTIME_ROOT}" OR
   NOT EXISTS "${AXIOM_GRPC_RUNTIME_ROOT}/lib/libgrpc.so")
    message(FATAL_ERROR
        "AXIOM_BUILD_SERVER requires AXIOM_GRPC_RUNTIME_ROOT with the corrected libgrpc.so. "
        "Build it using server/deps/build_grpc_runtime.py; see docs/production/server.md")
endif()
file(REAL_PATH "${AXIOM_GRPC_RUNTIME_ROOT}/lib/libgrpc.so" _axiom_grpc_runtime)
# Replace only the C runtime. System gRPC++ and its matching Abseil headers retain
# their existing compile usage and remain isolated from the engine's Abseil.
get_target_property(_axiom_grpc_links PkgConfig::AXIOM_GRPCPP INTERFACE_LINK_LIBRARIES)
set(_axiom_grpc_runtime_replaced FALSE)
set(_axiom_grpc_selected_links)
foreach(_library IN LISTS _axiom_grpc_links)
    if(_library STREQUAL "grpc" OR _library MATCHES "(^|/)libgrpc\\.so(\\.[0-9.]+)?$")
        list(APPEND _axiom_grpc_selected_links "${_axiom_grpc_runtime}")
        set(_axiom_grpc_runtime_replaced TRUE)
    else()
        list(APPEND _axiom_grpc_selected_links "${_library}")
    endif()
endforeach()
if(NOT _axiom_grpc_runtime_replaced)
    message(FATAL_ERROR "grpc++ pkg-config link metadata does not identify libgrpc.so")
endif()
set_property(TARGET PkgConfig::AXIOM_GRPCPP PROPERTY INTERFACE_LINK_LIBRARIES "${_axiom_grpc_selected_links}")
include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES "${_axiom_grpc_runtime}")
# Recheck the actual selected library on every configure, even in a reused build
# directory. A cached boolean must never assert that an unpatched library is safe.
unset(AXIOM_GRPC_RUNTIME_HAS_LIFETIME CACHE)
unset(AXIOM_GRPC_RUNTIME_HAS_LIFETIME)
check_cxx_source_compiles("extern \"C\" int axiom_grpc_subchannel_lifetime_v1();
int main() { return axiom_grpc_subchannel_lifetime_v1() != 1; }"
    AXIOM_GRPC_RUNTIME_HAS_LIFETIME)
cmake_pop_check_state()
if(NOT AXIOM_GRPC_RUNTIME_HAS_LIFETIME)
    message(FATAL_ERROR "Selected libgrpc.so lacks axiom_grpc_subchannel_lifetime_v1; the TLS teardown lifetime correction is required")
endif()
list(APPEND CMAKE_BUILD_RPATH "${AXIOM_GRPC_RUNTIME_ROOT}/lib")
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib/axiom")
find_package(Protobuf 3.15 REQUIRED)
find_program(AXIOM_GRPC_CPP_PLUGIN grpc_cpp_plugin REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
set(_generated ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${_generated})
add_custom_command(
    OUTPUT ${_generated}/axiom.pb.cc ${_generated}/axiom.pb.h
           ${_generated}/axiom.grpc.pb.cc ${_generated}/axiom.grpc.pb.h
    COMMAND protobuf::protoc
    ARGS --proto_path=${CMAKE_CURRENT_SOURCE_DIR} --cpp_out=${_generated}
         --grpc_out=${_generated} --plugin=protoc-gen-grpc=${AXIOM_GRPC_CPP_PLUGIN}
         ${CMAKE_CURRENT_SOURCE_DIR}/axiom.proto
    DEPENDS axiom.proto protobuf::protoc
    VERBATIM)
add_library(axiom_rpc_proto STATIC ${_generated}/axiom.pb.cc ${_generated}/axiom.grpc.pb.cc)
target_include_directories(axiom_rpc_proto PUBLIC ${_generated})
target_link_libraries(axiom_rpc_proto PUBLIC PkgConfig::AXIOM_GRPCPP protobuf::libprotobuf)

add_library(axiom_sessions STATIC sessions.cpp)
target_include_directories(axiom_sessions PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(axiom_sessions PRIVATE "$<LINK_ONLY:axiom_core>" OpenSSL::Crypto Threads::Threads)
add_library(axiom_transactions STATIC transactions.cpp)
target_include_directories(axiom_transactions PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(axiom_transactions PUBLIC axiom_sessions PRIVATE "$<LINK_ONLY:axiom_core>" OpenSSL::Crypto Threads::Threads)

add_library(axiom_http_metrics STATIC http_metrics.cpp)
target_include_directories(axiom_http_metrics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(axiom_http_metrics PRIVATE OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

add_library(axiom_server_telemetry STATIC telemetry.cpp)
target_include_directories(axiom_server_telemetry PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(axiom_server_logging STATIC logging.cpp)
target_include_directories(axiom_server_logging PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(axiom_server_logging PUBLIC axiom_server_telemetry PRIVATE nlohmann_json::nlohmann_json "$<LINK_ONLY:axiom_core>")

add_library(axiom_rpc STATIC service.cpp config.cpp)
target_include_directories(axiom_rpc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(axiom_rpc PUBLIC axiom_rpc_proto axiom_sessions axiom_transactions axiom_http_metrics axiom_server_telemetry axiom_server_logging PRIVATE nlohmann_json::nlohmann_json
    "$<LINK_ONLY:axiom_core>" Threads::Threads)
add_executable(axiomd daemon.cpp)
target_link_libraries(axiomd PRIVATE axiom_rpc nlohmann_json::nlohmann_json Threads::Threads)

if(BUILD_TESTING)
    add_executable(test_server_health ${PROJECT_SOURCE_DIR}/tests/test_server_health.cpp)
    target_link_libraries(test_server_health PRIVATE axiom_rpc)
    target_link_options(test_server_health PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync"
        "-Wl,--wrap=pwrite" "-Wl,--wrap=write")
    add_test(NAME server_health COMMAND test_server_health)
    set_tests_properties(server_health PROPERTIES TIMEOUT 60)
    add_executable(test_server_logging ${PROJECT_SOURCE_DIR}/tests/test_server_logging.cpp)
    target_link_libraries(test_server_logging PRIVATE axiom_server_logging nlohmann_json::nlohmann_json)
    add_test(NAME server_logging COMMAND test_server_logging)
    set_tests_properties(server_logging PROPERTIES TIMEOUT 30)
    add_executable(test_server_telemetry ${PROJECT_SOURCE_DIR}/tests/test_server_telemetry.cpp)
    target_link_libraries(test_server_telemetry PRIVATE axiom_server_telemetry Threads::Threads)
    add_test(NAME server_telemetry COMMAND test_server_telemetry)
    set_tests_properties(server_telemetry PROPERTIES TIMEOUT 30)
    add_executable(test_sessions ${PROJECT_SOURCE_DIR}/tests/test_sessions.cpp)
    target_link_libraries(test_sessions PRIVATE axiom_sessions Threads::Threads)
    target_link_options(test_sessions PRIVATE "-Wl,--wrap=fsync" "-Wl,--wrap=fdatasync")
    add_test(NAME sessions COMMAND test_sessions)
    set_tests_properties(sessions PROPERTIES TIMEOUT 180)
    add_executable(test_server_namespaces ${PROJECT_SOURCE_DIR}/tests/test_server_namespaces.cpp)
    target_link_libraries(test_server_namespaces PRIVATE axiom_sessions Threads::Threads)
    target_link_options(test_server_namespaces PRIVATE "-Wl,--wrap=fsync")
    add_test(NAME server_namespaces COMMAND test_server_namespaces)
    set_tests_properties(server_namespaces PROPERTIES TIMEOUT 180)
    add_executable(test_server_transactions ${PROJECT_SOURCE_DIR}/tests/test_server_transactions.cpp)
    target_link_libraries(test_server_transactions PRIVATE axiom_transactions Threads::Threads)
    add_test(NAME server_transactions COMMAND test_server_transactions)
    set_tests_properties(server_transactions PROPERTIES TIMEOUT 180)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(AXIOM_OPENSSL_EXECUTABLE openssl REQUIRED)
    add_executable(test_server ${PROJECT_SOURCE_DIR}/tests/test_server.cpp)
    target_link_libraries(test_server PRIVATE axiom_rpc Threads::Threads ${CMAKE_DL_LIBS})
    target_link_options(test_server PRIVATE
        "-Wl,--export-dynamic-symbol=SSL_CTX_free"
        "-Wl,--export-dynamic-symbol=grpc_shutdown")
    add_executable(test_server_config ${PROJECT_SOURCE_DIR}/tests/test_server_config.cpp)
    target_link_libraries(test_server_config PRIVATE axiom_rpc nlohmann_json::nlohmann_json)
    add_test(NAME server_config COMMAND test_server_config)
    set_tests_properties(server_config PROPERTIES TIMEOUT 30)
    add_test(NAME server_integration COMMAND ${Python3_EXECUTABLE}
        ${PROJECT_SOURCE_DIR}/tests/test_server_integration.py
        --daemon $<TARGET_FILE:axiomd> --client $<TARGET_FILE:test_server>
        --openssl ${AXIOM_OPENSSL_EXECUTABLE})
    set_tests_properties(server_integration PROPERTIES TIMEOUT 180)
endif()

install(TARGETS axiomd RUNTIME DESTINATION bin)
install(FILES "${_axiom_grpc_runtime}" DESTINATION lib/axiom RENAME libgrpc.so.29)
install(FILES axiom.proto DESTINATION share/axiom/proto)
