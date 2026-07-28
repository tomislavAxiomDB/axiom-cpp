#!/usr/bin/env bash
# Sample every task of PID at 50ms: epoch_ms tid state utime stime.
# Post-processing identifies merge partition workers by birth mid-run and
# computes their CPU fraction (utime+stime delta vs wall) and state mix.
PID=$1; OUT=$2
while [ -d /proc/$PID ]; do
  now=$(date +%s%3N)
  for st in /proc/$PID/task/*/stat; do
    # fields: tid (comm) state ... utime=14 stime=15
    line=$(cat "$st" 2>/dev/null) || continue
    rest=${line##*) }
    tid=${line%% *}
    set -- $rest
    echo "$now $tid $1 ${12} ${13}"
  done >> "$OUT"
  sleep 0.05
done
