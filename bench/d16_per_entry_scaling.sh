#!/usr/bin/env bash
# D16 -- PER-ENTRY SCALING CURVE.
#
# The question this answers: which of our costs are per-ENTRY and do they stay
# FLAT as the key count grows? A per-entry cost that is flat at 50M is fine at
# 1B; one that creeps is fatal. Constant-factor events (rotation, one-off
# stalls) are explicitly NOT what this measures -- they amortise away at scale.
#
# Measured at each N, all per-entry:
#   routing b/k          -- the TRLMap's M-axis claim (budget 11-13)
#   sweep ns/merged-key  -- OUR cost, on top of the LSM baseline (32% of merge)
#   body  ns/merged-key  -- the LSM baseline RocksDB also pays, for reference
#   wasted probes/Get    -- the R axis
#
# Workload SHAPE is held constant (churn-ops == N, i.e. one overwrite pass over
# a fixed keyspace) so that only N varies between points.
set -u
SP=${1:-bench/results}
mkdir -p "$SP"
cd /root/axiom-cpp || exit 1

for N in 50000000 200000000; do
  while pgrep -x axiom-cpp >/dev/null; do sleep 5; done   # serial: timing is invalid under contention
  LOG=$SP/d16_n${N}.log
  echo "RUNSTART n=$N log=$LOG"
  ./build/axiom-cpp --test-churn \
      --load "$N" --churn-ops "$N" --fixed-keyspace \
      --churn-threads 8 --get-threads 8 --flush-threads 20 \
      --skip-verify > "$LOG" 2>&1
  echo "RUNDONE n=$N exit=$?"
done

echo "=== D16 PER-ENTRY SUMMARY ==="
for N in 50000000 200000000; do
  LOG=$SP/d16_n${N}.log
  [ -f "$LOG" ] || continue
  echo "--- n=$N ---"
  # Sweep cost per key: each sweep line carries its own key count.
  awk '/route-flip sweep:/ {
         k=0; t=0;
         for (i=1;i<=NF;i++) {
           if ($i ~ /^keys=/)  { split($i,a,"="); k=a[2] }
           if ($i ~ /^total=/) { split($i,b,"="); sub(/s$/,"",b[2]); t=b[2] }
         }
         if (k>0 && t>0) { sk+=k; st+=t; n++ }
       }
       END { if (n) printf "  sweep      %7.1f ns/key  (%d sweeps, %.0f keys, %.2fs)\n",
                    st*1e9/sk, n, sk, st }' "$LOG"
  # Merge body per key, using the sweep key counts as the merged-key denominator.
  awk '/merge .* phases:/ { for (i=1;i<=NF;i++) if ($i ~ /^body=/) { split($i,a,"="); bt+=a[2] } }
       /route-flip sweep:/ { for (i=1;i<=NF;i++) if ($i ~ /^keys=/) { split($i,b,"="); bk+=b[2] } }
       END { if (bk) printf "  body       %7.1f ns/key\n", bt*1e9/bk }' "$LOG"
  grep -oE "TRLMap filter proper[^|]*" "$LOG" | tail -1 | sed 's/^/  /'
  grep -oE "routing total [0-9.]+ b\/k" "$LOG" | tail -1 | sed 's/^/  /'
  # Read amp: phase average over churn lines, not a peak window.
  awk '/wasted-probes\/get=/ { for (i=1;i<=NF;i++) if ($i ~ /^wasted-probes/) {
           split($i,a,"="); if (a[2]+0>0) { s+=a[2]; n++ } } }
       END { if (n) printf "  wastedprob %7.3f /get (phase avg of %d samples)\n", s/n, n }' "$LOG"
  grep -E "CHURN put-latency" "$LOG" | tail -1 | sed 's/^/  /'
done
