#!/bin/bash
# 100M HEAD-TO-HEAD MATRIX. Two questions, deliberately separated:
#
#   A) WHICH DESIGN WINS UNDER IDENTICAL CONSTRAINTS?  -> the MATCHED arms.
#      Both systems O_DIRECT, both with a 5ms WAL group fsync, both zstd-3, both bloom/
#      routing at ~11.4 b/e, both 8w/8r and a 10-job background budget, both universal
#      (size-tiered). Anything else and the first asymmetry decides the benchmark: the
#      dataset is ~17GB raw against 75GB of free RAM, so buffered RocksDB would serve most
#      Gets from host+guest page cache while axiom reads O_DIRECT every time.
#
#   B) WHAT WOULD YOU ACTUALLY DEPLOY?  -> each system AT ITS BEST.
#      RocksDB optimal: buffered I/O, 4GB block cache, leveled + dynamic level bytes,
#      pipelined writes, LZ4 hot / ZSTD bottommost, its own default durability.
#      axiom best: shipped config plus AXIOM_CMPRD_MAX=1, the one knob measured as a real
#      (non-overlapping, free) improvement -- read floor +85.8%.
#
# REPORT READS, WRITES AND WALL TOGETHER. On a shared device a read number alone is
# uninterpretable; that trap caught four separate results earlier today.
set -u
cd /root/axiom-cpp
wait_idle() { while pgrep -x axiom-cpp >/dev/null || pgrep -x fio >/dev/null || pgrep -x rocks_churn >/dev/null; do sleep 10; done; }
# The 64 GiB ceiling_truth fixture plus a ~28 GB rocks tree plus a ~13 GB axiom tree share
# this filesystem. An arm that runs out of space mid-churn fails in a way that reads exactly
# like a regression, so refuse to start one instead.
need_space() {
    local free_gb; free_gb=$(df -BG --output=avail /root/axiom-cpp | tail -1 | tr -dc '0-9')
    if [ "${free_gb:-0}" -lt 60 ]; then
        echo "=== ABORT: only ${free_gb}G free, need 60G for an arm"; exit 1
    fi
}
rocks() {
    local tag="$1"; shift
    wait_idle; need_space; rm -rf build/rocks-churn
    echo "=== ARM $tag [$*] $(date +%H:%M:%S)"
    ./build/rocks_churn --db /root/axiom-cpp/build/rocks-churn \
        --load 100000000 --churn-ops 100000000 --write-threads 8 --read-threads 8 \
        --bg-jobs 10 "$@" > "bench/results/h2h_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
ax() {
    local tag="$1"; shift
    # The churn test hardcodes data_dir = "build/churn-data" (src/main.cpp:3838) relative to
    # CWD, and wipes it itself at :3927 -- NOT build-noinst/, which is only where the binary
    # lives. Wiping the wrong path here was a no-op that merely looked like hygiene.
    wait_idle; need_space; rm -rf build/churn-data
    echo "=== ARM $tag [$*] $(date +%H:%M:%S)"
    # WAL_FSYNC_MS=5 is already the default (src/database.cpp:4022) and matches the rocks
    # harness's 5ms FlushWAL(true) thread. Stated explicitly so the durability setting of a
    # cross-system comparison is visible in the script rather than inherited from a default.
    env "$@" AXIOM_WAL_FSYNC_MS=5 AXIOM_MT_NEGFILTER=1 AXIOM_CMP_READ_PAGES=64 \
      AXIOM_PACE_MINSLEEP_US=0 \
      ./build-noinst/axiom-cpp --test-churn --load 100000000 --churn-ops 100000000 \
      --fixed-keyspace --load-threads 8 --churn-threads 8 --get-threads 8 \
      --flush-threads 8 --compaction-threads 2 --fixed-run-size --memtable-mb 32 \
      --report-every-s 1 --skip-verify > "bench/results/h2h_${tag}.log" 2>&1
    echo "=== ARM $tag rc=$? $(date +%H:%M:%S)"
}
ax    ax_matched  AXIOM_CMPRD_MAX=2
rocks rk_optimal  --preset optimal --write-buffer-mb 64 --bloom-bits 10
ax    ax_best     AXIOM_CMPRD_MAX=1
rocks rk_matched2 --direct 1 --wal-fsync-ms 5 --write-buffer-mb 64 --bloom-bits 11.4 --block-cache-mb 8
echo "=== H2H MATRIX DONE"
