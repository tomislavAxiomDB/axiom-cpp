# Rinne v14 handle-based compacting pool allocator.
# Vendored from the external rinne-alloc-v14 repo. Direct pool API only --
# the LD_PRELOAD interposer (rinne_preload.cpp) and the LLVM instrumentation
# pass are intentionally NOT vendored; axiom-cpp drives pin/translate/release
# manually from TRLMap.
#
# Build flags mirror the upstream Makefile: -std=c++17 -O3 -pthread.

add_library(rinne_rt STATIC
    src/pool_allocator.cpp
    src/rinne_rt.cpp
)

# Headers include each other by bare name (#include "handle_table.h"), so the
# include dir is PUBLIC: consumers that link rinne_rt also get the headers.
target_include_directories(rinne_rt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_compile_features(rinne_rt PUBLIC cxx_std_17)

# The allocator's hot paths assume optimized codegen; build at -O3 regardless
# of the consuming project's build type, matching upstream.
target_compile_options(rinne_rt PRIVATE -O3)

find_package(Threads REQUIRED)
target_link_libraries(rinne_rt PUBLIC Threads::Threads)
