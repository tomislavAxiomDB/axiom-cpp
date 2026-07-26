#!/bin/bash
# D6: block size x write-stream concurrency matrix. THE decisive test of the
# stream-interleaving hypothesis, and it needs no database code at all.
#
# HYPOTHESIS. Enlarging the write unit only helps when the writes land contiguously.
# Evidence from the 256KiB ABBA (n=2/arm, drift-cancelled):
#     post-load drain   -39.0%      post-churn drain  -43.7%      churn phase  -2.0%
# The drains run with inflight=1 -- ONE merge, therefore ONE write stream. Churn runs
# with up to 20 flush threads each owning its own AsyncPageWriter thread, i.e. ~20
# interleaved streams, and there the block size bought nothing. async_page_writer.h
# already records its own ceiling as "20 x 64KB O_DIRECT writers to separate files =
# 366 MB/s" against ~397 MB/s for large single-stream writes.
#
# PREDICTION. If the hypothesis holds, 1M-at-20-streams collapses back toward the
# 64K numbers, and the lever is write-stream CONSOLIDATION (a shared writer pool),
# not block size. If instead 1M holds its advantage at 20 streams, the hypothesis is
# dead and the churn result must be explained some other way.
#
# Separate files per job (--nrfiles/numjobs) deliberately mirrors how flushes write:
# concurrent appends to DIFFERENT files, not one shared file.
set -u
OUT=${1:-/root/axiom-cpp/bench/results}
DIR=${BENCH_DIR:-/root/axiom-cpp/build/fiotest}
DUR=${DUR:-30}
mkdir -p "$DIR" "$OUT"
CSV="$OUT/fio_matrix.csv"
echo "bs,streams,write_MBps,iops,lat_us_p99" > "$CSV"

echo "=== D6 WRITE-SHAPE MATRIX ($(date -u +%FT%TZ)) — ${DUR}s per cell ==="
printf "%-8s %-8s %12s %10s %12s\n" bs streams MB/s IOPS p99_us
for bs in 64k 256k 1m; do
  for nj in 1 2 4 8 20; do
    # size per job kept modest so 20 jobs still fit; each job gets its OWN file.
    J="$OUT/m_${bs}_${nj}.json"
    fio --name="m_${bs}_${nj}" --directory="$DIR" --rw=write --bs="$bs" \
        --numjobs="$nj" --size=2G --direct=1 --ioengine=libaio --iodepth=4 \
        --group_reporting --time_based --runtime="$DUR" --ramp_time=5 \
        --unlink=1 --output-format=json --output="$J" >/dev/null 2>&1
    read -r mb io p99 < <(python3 - "$J" <<'PY'
import json,sys
d=json.load(open(sys.argv[1]))["jobs"][0]["write"]
print(f'{d["bw"]/1000:.0f} {d["iops"]:.0f} {d["clat_ns"]["percentile"]["99.000000"]/1000:.0f}')
PY
)
    printf "%-8s %-8s %12s %10s %12s\n" "$bs" "$nj" "$mb" "$io" "$p99"
    echo "$bs,$nj,$mb,$io,$p99" >> "$CSV"
  done
done
echo
echo "Read the 20-stream column against the 1-stream column per block size."
echo "Collapse at high stream count => consolidate streams, do not enlarge blocks."
