#!/usr/bin/env bash
# Observe only the exact tracked run supplied at launch. No stop or cleanup.
# Each 3-second kernel trace is diagnostic and its interval must be excluded
# from an uninstrumented performance claim. Ends on run/PID change or at 600s.
set -euo pipefail
rd=${1:?tracked run directory required}
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
status=$rd/tracked-service.status
field() { awk -F= -v key="$1" '$1==key {value=$2} END {print value}' "$status"; }
unit=$(field unit); service_pid=$(field service_pid); pid=$(field ycsb_pid)
[[ $pid =~ ^[0-9]+$ && $service_pid =~ ^[0-9]+$ ]] || exit 2
echo "Observing unit=$unit service_pid=$service_pid ycsb_pid=$pid UTC=$(date -u +%FT%TZ)"
next=0
while [[ $(field state) == RUNNING && $(field ycsb_pid) == "$pid" ]]; do
  [[ $(systemctl --user show "$unit" -p MainPID --value) == "$service_pid" ]] || break
  [[ -d /proc/$pid ]] || break
  line=$(awk '/^[0-9-]+ [0-9:]+ [0-9]+ sec:.*SCAN:/ {line=$0} END {print line}' "$rd/run.log")
  elapsed=$(awk '{print $3}' <<< "$line")
  if [[ $elapsed =~ ^[0-9]+$ ]] && (( elapsed >= next )); then
    stem=$rd/block-scan-$(printf '%04d' "$elapsed")
    sudo -n bpftrace "$repo_root/bench/block_request_trace.bt" 259 6 3 > "$stem.txt" 2> "$stem.stderr"
    echo "Captured run_s=$elapsed UTC=$(date -u +%FT%TZ) output=$stem.txt"
    next=$((elapsed + 30))
    (( elapsed >= 600 )) && break
  fi
  sleep 2
done
echo "Observer finished UTC=$(date -u +%FT%TZ)"
