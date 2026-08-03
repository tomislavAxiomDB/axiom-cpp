#!/bin/bash
# Standalone build for the RocksDB head-to-head harness. Kept OUT of CMakeLists so the
# axiom build has no rocksdb dependency -- this is a benchmark tool, not part of the DB.
set -eu
cd /root/axiom-cpp
g++ -O2 -std=c++17 -o build/rocks_churn bench/rocks_churn.cpp \
    -lrocksdb -lzstd -lz -lbz2 -lsnappy -llz4 -ldl -lpthread
echo "built: build/rocks_churn"
