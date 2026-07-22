#!/bin/bash
set -u
SP=/tmp/claude-0/-root/4079691c-30aa-48ea-b88c-9b85006293f9/scratchpad
RES=$SP/sweep_results.txt
AX=/root/axiom-cpp/build
ROCKS=$SP/rocks
: > "$RES"

echo "=== AXIOM sweep ===" >> "$RES"
cd "$AX" || exit 1
# Baseline: fill-only (no FPR target) -> ~0.28% FPR, then dial p up.
run_ax() {
  local tag="$1"; shift
  rm -rf churn-data
  ./axiom-cpp --test-churn --seed 42 --load 2000000 --churn-ops 8000000 \
      --get-threads 8 --governor-fill 0.78 "$@" > "$SP/sweep_ax_$tag.log" 2>&1
  local line; line=$(grep "SWEEP" "$SP/sweep_ax_$tag.log" | tail -1)
  local pass; pass=$(grep -c "Churn test PASSED" "$SP/sweep_ax_$tag.log")
  echo "axiom $tag PASSED=$pass $line" >> "$RES"
}
run_ax baseline
run_ax p010 --governor-fpr 0.01
run_ax p020 --governor-fpr 0.02
run_ax p050 --governor-fpr 0.05
run_ax p100 --governor-fpr 0.10

echo "=== ROCKS sweep ===" >> "$RES"
cd "$ROCKS" || exit 1
run_rk() {
  local b="$1"
  ./rocks_fpr --seed 42 --load 2000000 --churn-ops 8000000 --bloom-bits "$b" \
      > "$SP/sweep_rk_b$b.log" 2>&1
  local line; line=$(grep "SWEEP" "$SP/sweep_rk_b$b.log" | tail -1)
  echo "rocks b=$b $line" >> "$RES"
}
for b in 4 6 8 10 12 14; do run_rk "$b"; done

echo "=== SWEEP COMPLETE ===" >> "$RES"
