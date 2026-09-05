#!/usr/bin/env bash
# Bisect the minimum SplinterDB cache that survives a Workload E run phase on an
# already-loaded store. Each probe reopens FLOOR_BASE_DB with a candidate
# splinterdb.cache_mb through bench/run_ycsb_range_e.sh (tracked unit), runs
# FLOOR_OPS operations, and is scored:
#   PASS  the unit exits with state=EXITED
#   HANG  the YCSB ops counter is unchanged for FLOOR_HANG_S seconds: gdb stacks are
#         captured to <result_dir>/hang-backtraces.txt and the run is stopped
#         through bench/stop_tracked_ycsb_run.sh
#   CRASH the unit went inactive without EXITED
# Search: FLOOR_START_MB first; then the midpoint of (largest failing, smallest
# passing) until the bracket is <= FLOOR_RESOLUTION_MB wide. Results append to
# <FLOOR_DIR>/floor.log, one line per probe, and floor.status carries the state.
set -uo pipefail
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
base_db=${FLOOR_BASE_DB:?}
records=${FLOOR_RECORDS:-1000000000}
ops=${FLOOR_OPS:-30000000}
start_mb=${FLOOR_START_MB:-2048}
known_pass_mb=${FLOOR_KNOWN_PASS_MB:-2560}   # smallest cache already known to pass (0 = none)
known_fail_mb=${FLOOR_KNOWN_FAIL_MB:-0}      # largest cache already known to fail
resolution_mb=${FLOOR_RESOLUTION_MB:-128}
hang_s=${FLOOR_HANG_S:-150}
disk_gb=${FLOOR_DISK_GB:-256}
tag=${FLOOR_TAG:-splinter-1b-floor}
floor_dir=${FLOOR_DIR:-}
foreground=${FLOOR_FOREGROUND:-false}
now_utc() { date -u +%FT%TZ; }

if [[ ${foreground} != true ]]; then
  stamp=$(date -u +%Y%m%dT%H%M%SZ)
  floor_dir=/mnt/nvme1/axiom-${tag}.${stamp}
  unit=axiom-ycsb-floor-${tag}-${stamp}
  mkdir -p "${floor_dir}"
  printf 'state=SUBMITTING\nunit=%s.service\nfloor_dir=%s\nbase_db=%s\nops=%s\nstart_mb=%s\nknown_pass_mb=%s\nknown_fail_mb=%s\nresolution_mb=%s\n' \
    "${unit}" "${floor_dir}" "${base_db}" "${ops}" "${start_mb}" "${known_pass_mb}" "${known_fail_mb}" "${resolution_mb}" > "${floor_dir}/floor.status"
  setenv_args=()
  while IFS='=' read -r k v; do setenv_args+=(--setenv="${k}=${v}"); done < <(env | grep -E '^(RANGE_E_|FLOOR_)')
  systemd-run --user --quiet --collect --unit="${unit}" --property=Type=exec \
    --property=KillMode=control-group --property=TimeoutStopSec=60s --property=LimitNOFILE=1048576 \
    "${setenv_args[@]}" --setenv=FLOOR_FOREGROUND=true --setenv=FLOOR_DIR="${floor_dir}" \
    --setenv=FLOOR_BASE_DB="${base_db}" --setenv=FLOOR_TAG="${tag}" \
    "${BASH_SOURCE[0]}"
  printf '[floor-tracked] unit=%s.service floor_dir=%s\n' "${unit}" "${floor_dir}"
  exit 0
fi

log=${floor_dir}/floor.log
status=${floor_dir}/floor.status
sed -i 's/^state=.*/state=RUNNING/' "${status}"
printf 'started_utc=%s\n' "$(now_utc)" >> "${status}"

probe() {  # $1 cache_mb -> prints PASS|HANG|CRASH and appends a floor.log line
  local mb=$1 out rd st unit pid spid last="" lastt ops_now res tp lat rss reads
  # serial guard: the previous run's fio post-bracket and unit must be gone too
  while pgrep -x ycsb >/dev/null || pgrep -x fio >/dev/null || systemctl --user list-units --no-legend 'axiom-ycsb-range-e-*' | grep -q .; do sleep 5; done
  # Probe on a reflink clone of the pristine base (XFS reflink=1: instant, shared
  # blocks). A hung SplinterDB that is killed leaves its store unmountable
  # ("Failed to mount existing SplinterDB instance"), which poisoned the shared
  # base once (2026-09-04 22:54); with a clone per probe a hang costs nothing.
  local clone=${floor_dir}/clone-c${mb}; rm -rf "${clone}"; mkdir -p "${clone}"
  cp --reflink=always "${base_db}/splinter.db" "${clone}/splinter.db" || { printf 'cache_mb=%s result=CLONE_FAILED\n' "${mb}" >> "${log}"; echo CRASH; return; }
  out=$(RANGE_E_TAG="${tag}-c${mb}" RANGE_E_ENGINE=splinter RANGE_E_RECORDS="${records}" RANGE_E_OPS="${ops}" \
        RANGE_E_PHASES=run RANGE_E_REUSE_DB="${clone}" RANGE_E_WORKLOAD_LETTER=E \
        RANGE_E_SPLINTER_CACHE_MB="${mb}" RANGE_E_SPLINTER_DISK_GB="${disk_gb}" \
        "${repo_root}/bench/run_ycsb_range_e.sh" 2>&1)
  rd=$(printf '%s\n' "${out}" | grep -oE 'result_dir=[^ ]+' | head -1 | cut -d= -f2)
  [[ -n ${rd} ]] || { printf 'cache_mb=%s result=LAUNCH_FAILED detail=%q\n' "${mb}" "${out}" >> "${log}"; echo CRASH; return; }
  st=${rd}/tracked-service.status
  lastt=$(date +%s); res=""
  while true; do
    sleep 10
    # PASS only when YCSB actually finished its run phase; a clean unit exit
    # without "Run runtime" is a crash or an open failure (exit=134 etc).
    if grep -q '^state=EXITED' "${st}" 2>/dev/null; then grep -q '^Run runtime' "${rd}/run.log" && res=PASS || res=CRASH; break; fi
    unit=$(awk -F= '$1=="unit"{print $2; exit}' "${st}")
    if [[ -n ${unit} ]] && ! systemctl --user is-active --quiet "${unit}"; then
      sleep 5; { grep -q '^state=EXITED' "${st}" && grep -q '^Run runtime' "${rd}/run.log"; } && res=PASS || res=CRASH; break
    fi
    ops_now=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec: [0-9]+ operations' "${rd}/run.log" 2>/dev/null | tail -1 | awk '{print $5}')
    if [[ -n ${ops_now} ]]; then
      if [[ ${ops_now} != "${last}" ]]; then last=${ops_now}; lastt=$(date +%s); fi
      if (( $(date +%s) - lastt > hang_s )) && ! grep -q '^Run runtime' "${rd}/run.log"; then
        pid=$(awk -F= '$1=="ycsb_pid"{print $2; exit}' "${st}")
        timeout 90 sudo -n gdb -batch -ex "set pagination off" -ex "thread apply all bt 8" -p "${pid}" > "${rd}/hang-backtraces.txt" 2>/dev/null
        spid=$(awk -F= '$1=="service_pid"{print $2; exit}' "${st}")
        "${repo_root}/bench/stop_tracked_ycsb_run.sh" "${st}" "${unit}" "${spid}" "$(now_utc)" >/dev/null 2>&1
        printf 'note=HUNG (ops counter %s unchanged %ss) stopped by floor probe %s; backtraces in hang-backtraces.txt\n' "${ops_now}" "${hang_s}" "$(now_utc)" >> "${st}"
        res=HANG; break
      fi
    fi
  done
  tp=$(grep -oE '^Run throughput\(ops/sec\): [0-9.e+]+' "${rd}/run.log" 2>/dev/null | awk '{print $NF}')
  lat=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec:' "${rd}/run.log" 2>/dev/null | tail -1 | grep -oE 'SCAN: Count=[0-9]+ Max=[0-9.]+ Min=[0-9.]+ Avg=[0-9.]+ 90=[0-9.]+ 99=[0-9.]+' | sed -E 's/.*Avg=([0-9.]+) 90=[0-9.]+ 99=([0-9.]+)/avg=\1us p99=\2us/')
  rss=$(grep -oE 'Maximum resident set size \(kbytes\): [0-9]+' "${rd}/time.log" 2>/dev/null | awk '{printf "%.2fGB", $NF/1048576}')
  reads=$(awk -v tp="${tp:-0}" '$1=="nvme1n1" && $2>100000{r+=$2; n++} END{if(n && tp>0) printf "%.1f", (r/n)/tp}' "${rd}/iostat.log" 2>/dev/null)
  ops_done=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec: [0-9]+ operations' "${rd}/run.log" 2>/dev/null | tail -1 | awk '{print $5}')
  rm -rf "${clone}"
  printf 'cache_mb=%s result=%s ops_done=%s run_ops_per_sec=%s scan_%s reads_per_scan=%s peak_rss=%s result_dir=%s utc=%s\n' \
    "${mb}" "${res}" "${ops_done:-0}" "${tp:--}" "${lat:-}" "${reads:--}" "${rss:--}" "${rd}" "$(now_utc)" >> "${log}"
  echo "${res}"
}

pass=${known_pass_mb}; fail=${known_fail_mb}
cand=${start_mb}
while true; do
  printf 'probe_utc=%s cache_mb=%s bracket=(%s,%s]\n' "$(now_utc)" "${cand}" "${fail}" "${pass}" >> "${status}"
  r=$(probe "${cand}")
  if [[ ${r} == CRASH ]]; then r=$(probe "${cand}"); fi
  if [[ ${r} == CRASH ]]; then printf 'state=FAILED\nreason=repeated CRASH at cache_mb=%s\n' "${cand}" >> "${status}"; exit 1; fi
  if [[ ${r} == PASS ]]; then pass=${cand}; else fail=${cand}; fi
  if (( pass > 0 && pass - fail <= resolution_mb )); then break; fi
  if (( pass == 0 )); then cand=$(( cand * 2 ))          # nothing passed yet: go up
  elif (( fail == 0 )); then cand=$(( cand / 2 ))        # nothing failed yet: go down
  else cand=$(( (pass + fail) / 2 )); fi
  (( cand < 64 )) && { fail=${cand}; break; }
done
printf 'state=EXITED\nfinished_utc=%s\nlargest_fail_mb=%s\nsmallest_pass_mb=%s\n' "$(now_utc)" "${fail}" "${pass}" >> "${status}"
printf 'FLOOR: largest failing cache_mb=%s smallest passing cache_mb=%s (resolution %s MB)\n' "${fail}" "${pass}" "${resolution_mb}" >> "${log}"
