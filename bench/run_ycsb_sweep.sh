#!/usr/bin/env bash
# Serial YCSB sweep for one engine at one scale: a single load, then run phases
# for a list of core workloads on the SAME loaded database, each as its own
# tracked unit through bench/run_ycsb_range_e.sh (fio brackets, iostat, RSS
# sampler, status file), with a progress watchdog that stops a hung run through
# bench/stop_tracked_ycsb_run.sh and continues with the next workload.
#
#   SWEEP_ENGINE=splinter SWEEP_RECORDS=1000000000 SWEEP_TAG=splinter-1b-c2g \
#   SWEEP_WORKLOADS="C:1000000000 B:1000000000 A:1000000000 F:1000000000 D:1000000000 E:100000000" \
#   RANGE_E_SPLINTER_CACHE_MB=2048 RANGE_E_SPLINTER_THREADS=40 ... bench/run_ycsb_sweep.sh
#
# The sweep itself runs as a systemd user unit (axiom-ycsb-sweep-<tag>-<stamp>)
# so it survives the operator's session. Results: /mnt/nvme1/axiom-sweep-<tag>.<stamp>/
#   sweep.status   state, steps, per-step result dirs
#   summary.tsv    one row per step: workload, ops, state, seconds, ops/s, latencies, RSS
# Workload order defaults to C B A F D E: read-only and update workloads before
# the inserting ones (D, E) change the key space. Every RANGE_E_* variable in
# the environment is forwarded to each step unchanged (engine tuning lives there).
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
engine=${SWEEP_ENGINE:-axiom}
records=${SWEEP_RECORDS:-1000000000}
tag=${SWEEP_TAG:-sweep}
workloads=${SWEEP_WORKLOADS:-"C:1000000000 B:1000000000 A:1000000000 F:1000000000 D:1000000000 E:100000000"}
threads=${SWEEP_THREADS:-96}
watchdog_s=${SWEEP_WATCHDOG_S:-300}   # no ops-counter progress for this long => hung
db_root=${SWEEP_DB_ROOT:-/mnt/nvme1}
foreground=${SWEEP_FOREGROUND:-false}
sweep_dir=${SWEEP_DIR:-}
skip_load_db=${SWEEP_REUSE_DB:-}      # reuse an existing loaded db dir, skip the load step
# Run every step on an XFS reflink clone of the loaded store (default on for
# splinter): a hung SplinterDB that is killed leaves its store unmountable, which
# would fail every later workload; a clone per step also gives each workload the
# same pristine store. Axiom/RocksDB reopen the store in place (sequential
# semantics, the YCSB convention) unless SWEEP_CLONE_PER_STEP=true.
clone_per_step=${SWEEP_CLONE_PER_STEP:-$([[ ${engine} == splinter ]] && echo true || echo false)}

now_utc() { date -u +%FT%TZ; }

if [[ ${foreground} != true ]]; then
  if pgrep -x ycsb >/dev/null || systemctl --user list-units --no-legend 'axiom-ycsb-*' | grep -q .; then
    printf 'refusing to launch: a ycsb process or axiom-ycsb-* unit is active\n' >&2; exit 2
  fi
  stamp=$(date -u +%Y%m%dT%H%M%SZ)
  sweep_dir=${db_root}/axiom-sweep-${tag}.${stamp}
  unit=axiom-ycsb-sweep-${tag}-${stamp}
  mkdir -p "${sweep_dir}"
  {
    printf 'state=SUBMITTING\nunit=%s.service\nsweep_dir=%s\nsubmitted_utc=%s\n' "${unit}" "${sweep_dir}" "$(now_utc)"
    printf 'engine=%s\nrecords=%s\nthreads=%s\nworkloads=%s\nwatchdog_s=%s\nreuse_db=%s\n' \
      "${engine}" "${records}" "${threads}" "${workloads}" "${watchdog_s}" "${skip_load_db}"
    env | grep -E '^RANGE_E_' | sed 's/^/env_/' || true
  } > "${sweep_dir}/sweep.status"
  # forward every RANGE_E_* and SWEEP_* variable into the unit
  setenv_args=()
  while IFS='=' read -r k v; do setenv_args+=(--setenv="${k}=${v}"); done < <(env | grep -E '^(RANGE_E_|SWEEP_)')
  systemd-run --user --quiet --collect --unit="${unit}" \
    --property=Type=exec --property=KillMode=control-group --property=TimeoutStopSec=60s \
    --property=LimitNOFILE=1048576 \
    "${setenv_args[@]}" \
    --setenv=SWEEP_FOREGROUND=true --setenv=SWEEP_DIR="${sweep_dir}" \
    --setenv=SWEEP_ENGINE="${engine}" --setenv=SWEEP_RECORDS="${records}" \
    --setenv=SWEEP_TAG="${tag}" --setenv=SWEEP_WORKLOADS="${workloads}" \
    --setenv=SWEEP_THREADS="${threads}" --setenv=SWEEP_WATCHDOG_S="${watchdog_s}" \
    --setenv=SWEEP_REUSE_DB="${skip_load_db}" --setenv=SWEEP_CLONE_PER_STEP="${clone_per_step}" \
    "${BASH_SOURCE[0]}"
  printf '[sweep-tracked] unit=%s.service sweep_dir=%s\n' "${unit}" "${sweep_dir}"
  exit 0
fi

# ---------------- inside the unit ----------------
status=${sweep_dir}/sweep.status
summary=${sweep_dir}/summary.tsv
sed -i 's/^state=.*/state=RUNNING/' "${status}"
printf 'started_utc=%s\nservice_pid=%s\n' "$(now_utc)" "$$" >> "${status}"
printf 'step\tworkload\toperations\tstate\tseconds\tops_per_sec\tlatency_summary\tpeak_rss_kib\tresult_dir\n' > "${summary}"

# Launch one tracked step and block until it exits or the watchdog stops it.
# Prints "<state> <result_dir>" ; state in EXITED|HUNG|FAILED.
run_step() {
  local label=$1 phases=$2 wl=$3 ops=$4 reuse=$5
  local out result_dir st
  # serial guard: never launch while a previous ycsb lingers
  while pgrep -x ycsb >/dev/null; do sleep 5; done
  out=$(RANGE_E_TAG="${tag}-${label}" RANGE_E_ENGINE="${engine}" RANGE_E_RECORDS="${records}" \
        RANGE_E_OPS="${ops}" RANGE_E_THREADS="${threads}" RANGE_E_PHASES="${phases}" \
        RANGE_E_WORKLOAD_LETTER="${wl}" RANGE_E_REUSE_DB="${reuse}" \
        "${repo_root}/bench/run_ycsb_range_e.sh" 2>&1)
  result_dir=$(printf '%s\n' "${out}" | grep -oE 'result_dir=[^ ]+' | head -1 | cut -d= -f2)
  if [[ -z ${result_dir} ]]; then
    printf 'step=%s launch_failed=%q\n' "${label}" "${out}" >> "${status}"
    printf 'FAILED -\n'; return
  fi
  printf 'step=%s result_dir=%s launched_utc=%s\n' "${label}" "${result_dir}" "$(now_utc)" >> "${status}"
  st=${result_dir}/tracked-service.status
  local unit last_ops="" last_change=$(date +%s) ops_now
  while true; do
    sleep 15
    # EXITED counts only if YCSB finished its phase; a clean unit exit without a
    # "Load/Run runtime" line is a crash or an open failure and scores FAILED.
    if grep -q '^state=EXITED' "${st}" 2>/dev/null; then
      grep -qE '^(Load|Run) runtime' "${result_dir}/run.log" && printf 'EXITED %s\n' "${result_dir}" || printf 'FAILED %s\n' "${result_dir}"; return
    fi
    unit=$(awk -F= '$1=="unit"{print $2; exit}' "${st}")
    if [[ -n ${unit} ]] && ! systemctl --user is-active --quiet "${unit}"; then
      sleep 5
      if grep -q '^state=EXITED' "${st}" && grep -qE '^(Load|Run) runtime' "${result_dir}/run.log"; then printf 'EXITED %s\n' "${result_dir}"; return; fi
      printf 'FAILED %s\n' "${result_dir}"; return
    fi
    # progress watchdog on the YCSB ops counter (only once a progress line exists)
    ops_now=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec: [0-9]+ operations' "${result_dir}/run.log" 2>/dev/null | tail -1 | awk '{print $5}')
    if [[ -n ${ops_now} ]]; then
      if [[ ${ops_now} != "${last_ops}" ]]; then last_ops=${ops_now}; last_change=$(date +%s); fi
      # a phase boundary (load->run) resets the counter; treat a *changed* value as progress,
      # and the same value for watchdog_s as a hang (YCSB prints every 10 s while alive).
      if (( $(date +%s) - last_change > watchdog_s )) && ! grep -qE '^(Load|Run) runtime' <(tail -50 "${result_dir}/run.log"); then
        local spid; spid=$(awk -F= '$1=="service_pid"{print $2; exit}' "${st}")
        printf 'step=%s HUNG: ops counter %s unchanged for %ss; stopping %s\n' "${label}" "${ops_now}" "${watchdog_s}" "${unit}" >> "${status}"
        "${repo_root}/bench/stop_tracked_ycsb_run.sh" "${st}" "${unit}" "${spid}" "$(now_utc)" >> "${status}" 2>&1 || true
        printf 'note=HUNG: stopped by sweep watchdog at %s, ops counter %s unchanged for %ss\n' "$(now_utc)" "${ops_now}" "${watchdog_s}" >> "${st}"
        printf 'HUNG %s\n' "${result_dir}"; return
      fi
    fi
  done
}

summarize() {
  local step=$1 wl=$2 ops=$3 state=$4 rd=$5
  local secs="-" rate="-" lat="-" rss="-"
  if [[ -d ${rd} ]]; then
    secs=$(grep -oE '^(Run|Load) runtime\(sec\): [0-9.]+' "${rd}/run.log" 2>/dev/null | tail -1 | awk '{print $NF}')
    rate=$(grep -oE '^(Run|Load) throughput\(ops/sec\): [0-9.e+]+' "${rd}/run.log" 2>/dev/null | tail -1 | awk '{print $NF}')
    lat=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec:' "${rd}/run.log" 2>/dev/null | tail -1 \
          | grep -oE '\[[A-Z-]+: Count=[0-9]+ Max=[0-9.]+ Min=[0-9.]+ Avg=[0-9.]+ 90=[0-9.]+ 99=[0-9.]+' \
          | sed -E 's/\[([A-Z-]+): Count=[0-9]+ Max=[0-9.]+ Min=[0-9.]+ Avg=([0-9.]+) 90=[0-9.]+ 99=([0-9.]+)/\1 avg=\2us p99=\3us/' | tr '\n' ';')
    rss=$(grep -oE 'Maximum resident set size \(kbytes\): [0-9]+' "${rd}/time.log" 2>/dev/null | awk '{print $NF}')
  fi
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "${step}" "${wl}" "${ops}" "${state}" "${secs:--}" "${rate:--}" "${lat:--}" "${rss:--}" "${rd}" >> "${summary}"
}

# ---- step 0: load ----
if [[ -n ${skip_load_db} ]]; then
  db_dir=${skip_load_db}
  printf 'load=skipped reuse_db=%s\n' "${db_dir}" >> "${status}"
else
  read -r state rd < <(run_step load load E "${records}" "")
  summarize load LOAD "${records}" "${state}" "${rd}"
  if [[ ${state} != EXITED ]]; then
    printf 'state=FAILED\nfailed_step=load\nfinished_utc=%s\n' "$(now_utc)" >> "${status}"; exit 1
  fi
  db_dir=${rd}/db
fi

# ---- run phases on the same database ----
i=0
for spec in ${workloads}; do
  wl=${spec%%:*}; ops=${spec##*:}; i=$((i+1))
  step_db=${db_dir}
  if [[ ${clone_per_step} == true ]]; then
    step_db=${sweep_dir}/clone-run${i}-${wl}; rm -rf "${step_db}"; mkdir -p "${step_db}"
    for f in "${db_dir}"/*; do cp -r --reflink=auto "${f}" "${step_db}/"; done
  fi
  read -r state rd < <(run_step "run${i}-${wl}" run "${wl}" "${ops}" "${step_db}")
  summarize "run${i}" "${wl}" "${ops}" "${state}" "${rd}"
  [[ ${clone_per_step} == true ]] && rm -rf "${step_db}"
  # after a hang or failure the engine may have left the db in a state that
  # cannot be reopened; try the next workload anyway and let its status say.
done

printf 'state=EXITED\nfinished_utc=%s\ndb_dir=%s\n' "$(now_utc)" "${db_dir}" >> "${status}"
