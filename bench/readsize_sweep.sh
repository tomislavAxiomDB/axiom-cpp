#!/usr/bin/env bash
# COMPACTION READ SIZE: the one device-bound knob that was never swept.
#
# WHY NOW. The read channel is the resource measured to saturate, and it is
# contended READ-vs-READ (compaction refill vs Gets), not read-vs-write:
#   cmp-rd   get-rd   readTotal   per-Get pread
#       0      154       154          39.6us     <- beats fio's 65us calibration
#      13      113       126          64.2us
#     181      108       289         110.6us
#     335       37       372         438.2us     <- 11x, readTotal at the ~360-386 ceiling
# Meanwhile the frontier sweep shows writes are ~94% independent of reads (reads
# lose 5.6% of bandwidth while writes ramp 0->350 MiB/s, read p50 unmoved at 65us),
# so the write side has headroom and the read side does not.
#
# Read SIZE has never been tested. The prior work QUARTERED the 1MB chunk (4x256KB
# concurrent preads, no effect on refill) and concluded read DEPTH was a dead end --
# correct for depth, but it left size unexplored, and size is the only knob that
# changes bandwidth efficiency per request on a saturated channel.
#
# GATE FIRST. This changes page arithmetic in the merge read path
# (LogicalToFileOffset / PageValid / straddle handling), which is exactly the class
# of bug that cost 2.1M missing keys once before. The targeted reader/compaction
# tests run at BOTH the default and the largest size, and the sweep is ABORTED if
# either fails -- a perf sweep over a broken reader is worse than no sweep.
#
# MEMORY: bounded by CURSORS, never by item count -- 2 buffers x chunk x (K inputs
# x partitions), so ~32MB per merge at 1MB and ~128MB at 4MB. The run prints an RSS
# decomposition; check bits/entry does not move before adopting anything above 2MB.
set -u
cd /root/axiom-cpp || exit 1
D=bench/results/readsize_driver.log

echo "=== GATE: reader + compaction tests at 256 and 1024 pages ===" >> "$D"
for P in 256 1024; do
  for T in --test-sorted-run-reader --test-compaction; do
    while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
    # WIPE THE FIXED TEST DIR FIRST. These tests use build/test-data as a hardcoded
    # path and do NOT clean it, so leftovers from any earlier test make the next one
    # fail on stale buckets. That produced a FALSE "GATE FAILED pages=256" -- at the
    # UNCHANGED default -- which looked exactly like a regression in the read-size
    # change; `rm -rf build/test-data` then passed 8000 entries with the identical
    # binary. A gate that can fail for reasons unrelated to what it gates is worse
    # than no gate, because the abort is believable.
    rm -rf build/test-data
    if AXIOM_CMP_READ_PAGES=$P ./build/axiom-cpp $T >> "$D" 2>&1; then
      echo "GATE ok pages=$P $T" >> "$D"
    else
      echo "GATE FAILED pages=$P $T -- ABORTING SWEEP" >> "$D"
      echo READSIZEABORT >> "$D"; exit 1
    fi
  done
done

COMMON="--test-churn --load 20000000 --churn-ops 60000000 --fixed-keyspace
        --load-threads 8 --churn-threads 8 --get-threads 8 --flush-threads 8
        --compaction-threads 2 --fixed-run-size --memtable-mb 32"

# 256=1MiB (current default), 512=2MiB, 1024=4MiB. Bracketed, and each arm also
# carries the pacing carry so the sweep sits in the configuration under consideration.
for P in 256 512 1024; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  ./bench/fiocal.sh "cal_pre_rs$P" >> "$D" 2>&1
  while pgrep -x axiom-cpp >/dev/null; do sleep 2; done
  L=bench/results/rs${P}.log
  echo "=== ARM read_pages=$P ($((P*4/1024))MiB, AXIOM_PACE_COMPENSATE=1) -> $L" >> "$D"
  AXIOM_CMP_READ_PAGES=$P AXIOM_PACE_COMPENSATE=1 ./build/axiom-cpp $COMMON > "$L" 2>&1
  echo "ARM read_pages=$P exit=$?" >> "$D"
done
./bench/fiocal.sh cal_post_rs >> "$D" 2>&1
echo READSIZEDONE >> "$D"
