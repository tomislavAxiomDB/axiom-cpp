#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ycsb_root=${repo_root}/third_party/YCSB-cpp
splinter_root=${repo_root}/third_party/splinterdb
jobs=${BENCH_BUILD_JOBS:-$(nproc)}

"${repo_root}/bench/check_benchmark_dependencies.sh"

for required in "${ycsb_root}/CMakeLists.txt" "${splinter_root}/Makefile"; do
  if [[ ! -f ${required} ]]; then
    printf 'missing vendored source: %s\n' "${required}" >&2
    exit 2
  fi
done

make -C "${splinter_root}" -j"${jobs}" libs

configure_ycsb() {
  local build_dir=$1 binding=$2
  shift 2
  cmake -S "${ycsb_root}" -B "${build_dir}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=OFF \
    -DHDR_HISTOGRAM_BUILD_PROGRAMS=OFF \
    -DBIND_AXIOM=OFF \
    -DBIND_ROCKSDB=OFF \
    -DBIND_SPLINTERDB=OFF \
    -D"${binding}"=ON "$@"
  cmake --build "${build_dir}" -j"${jobs}"
}

configure_ycsb "${ycsb_root}/build-axiom" BIND_AXIOM \
  -DAXIOM_ROOT="${repo_root}"
configure_ycsb "${ycsb_root}/build-rocks" BIND_ROCKSDB
configure_ycsb "${ycsb_root}/build-splinter" BIND_SPLINTERDB \
  -DSPLINTERDB_ROOT="${splinter_root}"

for binary in \
  "${ycsb_root}/build-axiom/ycsb" \
  "${ycsb_root}/build-rocks/ycsb" \
  "${ycsb_root}/build-splinter/ycsb"; do
  test -x "${binary}"
  printf '%s  %s\n' "$(sha256sum "${binary}" | awk '{print $1}')" "${binary}"
done
