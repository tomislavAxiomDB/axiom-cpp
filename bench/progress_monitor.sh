#!/usr/bin/env bash
set -u

log=${1:?usage: progress_monitor.sh BENCH_LOG [INTERVAL_SECONDS]}
interval=${2:-10}

while true; do
    stamp=$(date -u +%H:%M:%S)
    progress=$(grep -aE 'loaded [0-9]+/|load done|churn [0-9]+/|churn done|post-load drain|post-churn drain|Churn test (PASSED|FAILED)' "$log" | tail -1 || true)
    window=$(grep -aE '\[[0-9.]+ s\] w/s=' "$log" | tail -1 || true)
    peak=$(grep -a 'SEGPEAK ' "$log" | tail -1 || true)
    worst=$(grep -a 'SEGWORST ' "$log" | tail -1 || true)
    printf '[%s] %s\n' "$stamp" "${progress:-waiting for progress}"
    if [[ -n "$window" ]]; then printf '  window %s\n' "$window"; fi
    if [[ -n "$peak" ]]; then printf '  %s\n' "$peak"; fi
    if [[ -n "$worst" ]]; then printf '  %s\n' "$worst"; fi
    if grep -aqE 'Churn test (PASSED|FAILED)' "$log"; then break; fi
    sleep "$interval"
done
