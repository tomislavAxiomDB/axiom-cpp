#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
splinter_root=${SPLINTERDB_ROOT:-${repo_root}/third_party/splinterdb}

g++ -O2 -std=c++17 \
    -DSPLINTERDB_PLATFORM_DIR=platform_linux \
    -I"${splinter_root}/include" \
    -L"${splinter_root}/build/release/lib" \
    -Wl,-rpath,"${splinter_root}/build/release/lib" \
    -o build/splinter_churn bench/splinter_churn.cpp \
    -lsplinterdb -laio -lconfig -lxxhash -lpthread

echo "built: build/splinter_churn"
