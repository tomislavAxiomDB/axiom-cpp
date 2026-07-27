#!/usr/bin/env bash
# Standard correctness gate: ONE TRLMap concurrency torture + the 20M bit-line.
# Runs serially (timing is invalid under contention; correctness is not, but the
# bit-line's routing figure is reported and should be comparable run to run).
# Raw output per stage; grep the files, never pipe a live run through grep.
set -u
SP=${1:-bench/results}
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "GATE 1/2 torture -> $SP/gate_torture.log"
./build/axiom-cpp --test-batch-torture > "$SP/gate_torture.log" 2>&1
echo "GATE 1/2 exit=$?"

while pgrep -x axiom-cpp >/dev/null; do sleep 5; done
echo "GATE 2/2 bit-line 20M -> $SP/gate_bitline.log"
# --clear-data is MANDATORY, not hygiene. Tier membership is implicit in the bucket id, so
# the constructor reconstructs the tier count by inverting the id->tier mapping over the
# markers it finds (tiers_needed = 2 + (max_marker_id - s0)/s). Leftover markers from a
# previous run -- especially one at a different K_t, since the ranges are functions of K_t
# -- re-partition into a different number of tiers. Observed 2026-07-26: a run inherited
# stale markers and reported 10 runs across 9 tiers for 2.7M keys, where the cascade allows
# at most 3-4. The verdict was meaningless and the shape looked like a compaction bug.
# --get-threads 8: the verification scan is SHARDED across this (main.cpp: "Sharded across
# --get-threads for parallel-read validation"), and the test defaults it to 1. A 20M-key
# verify at one thread took ~60 MINUTES of wall clock per gate, which is why iteration on
# this project was measured in hours. Eight threads on 8 vCPUs cuts it to roughly a tenth
# and validates the SAME keys -- concurrency changes nothing about what is checked, and a
# multi-threaded read path is closer to how the database is actually used.
./build/axiom-cpp --test-tiered-db --clear-data --get-threads 8 --num-insertions 20000000 \
    > "$SP/gate_bitline.log" 2>&1
echo "GATE 2/2 exit=$?"

echo "=== VERDICT ==="
grep -E "torture done|failures" "$SP/gate_torture.log" | tail -3
grep -Ei "PASSED|FAILED|missing|mismatch|false hit|bits/key|tripwire" "$SP/gate_bitline.log" | tail -12
