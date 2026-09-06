#!/usr/bin/env bash
# Serial A/B ladder for the I/O scheduler depth unit (IoScheduler::Mode) on one
# binary, adjacent arms, 10M records, 96 threads. Each arm is a tracked
# bench/run_ycsb_range_e.sh unit (load + run in one process); the next arm
# starts only after the previous unit has exited and its fio post-bracket is
# gone. Summary lines append to ${AB_OUT}/summary.tsv.
#
# Arms (2026-09-06):
#   C-ops    Workload C (100% Get), admission on, depth in ops    = today's default
#   C-off    Workload C, AXIOM_IO_SCHED_MODE=off                   = no admission
#   E-bypass Workload E, scan waves bypass admission               = today's default
#   E-units  Workload E, AXIOM_SCAN_IO_SCHED=1 AXIOM_IO_SCHED_MODE=units (wave = N requests)
#   E-ops    Workload E, AXIOM_SCAN_IO_SCHED=1 (wave = 1 op)       = the 24K arm
#   C-latency / E-latency  the 2026-09-06 redesign (AXIOM_IO_SCHED_MODE=latency,
#            the new default; foreground never waits, background yields)
#   C-legacy / E-legacy    the pre-redesign engine (AXIOM_IO_SCHED_MODE=legacy-ops)
# After the redesign the binary's default is `latency`, so the ops/units/off arms
# must name their mode explicitly; they do below.
set -uo pipefail
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
records=${AB_RECORDS:-10000000}
ops_c=${AB_OPS_C:-5000000}
ops_e=${AB_OPS_E:-2000000}
arms=${AB_ARMS:-"C-latency C-off C-legacy E-latency E-off E-legacy"}
out=${AB_OUT:-/mnt/nvme1/axiom-io-sched-ab.$(date -u +%Y%m%dT%H%M%SZ)}
mkdir -p "${out}"
summary=${out}/summary.tsv
printf 'arm\tworkload\tenv\tload_s\trun_ops_per_sec\top_avg_us\top_p99_us\tsched_mode\tproductive_depth\tget_wait_ms\tscan_wait_ms\tget_grants\tscan_grants\tsys_time_s\tresult_dir\n' > "${summary}"
now_utc() { date -u +%FT%TZ; }
wait_quiet() { while pgrep -x ycsb >/dev/null || pgrep -x fio >/dev/null || systemctl --user list-units --no-legend 'axiom-ycsb-range-e-*' | grep -q .; do sleep 5; done; }

run_arm() {  # name letter ops extra_env
  local name=$1 letter=$2 ops=$3 extra=$4 launch rd st
  wait_quiet
  launch=$(RANGE_E_TAG="iosched-${name}" RANGE_E_ENGINE=axiom RANGE_E_RECORDS="${records}" RANGE_E_OPS="${ops}" \
           RANGE_E_WORKLOAD_LETTER="${letter}" RANGE_E_EXTRA_ENV="${extra}" \
           "${repo_root}/bench/run_ycsb_range_e.sh" 2>&1)
  rd=$(printf '%s\n' "${launch}" | grep -oE 'result_dir=[^ ]+' | head -1 | cut -d= -f2)
  [[ -n ${rd} ]] || { printf '%s\t%s\t%s\tLAUNCH_FAILED\t%q\n' "${name}" "${letter}" "${extra}" "${launch}" >> "${summary}"; return 1; }
  printf '[ab] %s arm=%s result_dir=%s\n' "$(now_utc)" "${name}" "${rd}"
  st=${rd}/tracked-service.status
  while ! grep -qE '^state=(EXITED|STOPPED|FAILED)' "${st}" 2>/dev/null; do sleep 10; done
  wait_quiet
  local op load tp avg p99 sched mode depth gw sw gg sg sys
  op=$([[ ${letter} == E ]] && echo SCAN || echo READ)
  load=$(grep -oE '^Load runtime\(sec\): [0-9.]+' "${rd}/run.log" | awk '{print $NF}')
  tp=$(grep -oE '^Run throughput\(ops/sec\): [0-9.e+]+' "${rd}/run.log" | awk '{print $NF}')
  avg=$(grep -E '^[0-9-]+ [0-9:]+ [0-9]+ sec:' "${rd}/run.log" | tail -1 | grep -oE "${op}: Count=[0-9]+ Max=[0-9.]+ Min=[0-9.]+ Avg=[0-9.]+ 90=[0-9.]+ 99=[0-9.]+" | sed -E 's/.*Avg=([0-9.]+) 90=[0-9.]+ 99=([0-9.]+)/\1 \2/')
  p99=${avg#* }; avg=${avg% *}
  sched=$(grep -E '^\[axiom-io-scheduler\] phase=foreground' "${rd}/run.log" | tail -1)
  mode=$(printf '%s' "${sched}" | grep -oE 'mode=[a-z-]+' | cut -d= -f2)
  depth=$(printf '%s' "${sched}" | grep -oE 'productive_depth=[0-9]+' | cut -d= -f2)
  gw=$(printf '%s' "${sched}" | grep -oE 'get-rd=\{[^}]*\}' | grep -oE 'wait_ns:[0-9]+' | cut -d: -f2 | awk '{printf "%.0f", $1/1e6}')
  sw=$(printf '%s' "${sched}" | grep -oE 'scan-rd=\{[^}]*\}' | grep -oE 'wait_ns:[0-9]+' | cut -d: -f2 | awk '{printf "%.0f", $1/1e6}')
  gg=$(printf '%s' "${sched}" | grep -oE 'get-rd=\{[^}]*\}' | grep -oE 'grants:[0-9]+' | cut -d: -f2)
  sg=$(printf '%s' "${sched}" | grep -oE 'scan-rd=\{[^}]*\}' | grep -oE 'grants:[0-9]+' | cut -d: -f2)
  sys=$(grep -oE 'System time \(seconds\): [0-9.]+' "${rd}/time.log" | awk '{print $NF}')
  lt=$(printf '%s' "${sched}" | grep -oE 'bg_limit_units=[0-9]+|fg_lat_us=[0-9]+|fg_base_us=[0-9]+|throttles=[0-9]+|releases=[0-9]+|idle_opens=[0-9]+|bg_waits=[0-9]+|bg_wait_ms=[0-9]+' | tr '\n' ' ')
  [[ -n ${lt} ]] && printf '[ab] %s latency-engine: %s\n' "${name}" "${lt}"
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
    "${name}" "${letter}" "${extra:--}" "${load:--}" "${tp:--}" "${avg:--}" "${p99:--}" "${mode:--}" "${depth:--}" "${gw:--}" "${sw:--}" "${gg:--}" "${sg:--}" "${sys:--}" "${rd}" >> "${summary}"
}

for arm in ${arms}; do
  case ${arm} in
    C-ops)      run_arm C-ops      C "${ops_c}" "AXIOM_IO_SCHED_MODE=legacy-ops" ;;
    C-legacy)   run_arm C-legacy   C "${ops_c}" "AXIOM_IO_SCHED_MODE=legacy-ops" ;;
    C-off)      run_arm C-off      C "${ops_c}" "AXIOM_IO_SCHED_MODE=off" ;;
    C-latency)  run_arm C-latency  C "${ops_c}" "AXIOM_IO_SCHED_MODE=latency" ;;
    E-bypass)   run_arm E-bypass   E "${ops_e}" "AXIOM_IO_SCHED_MODE=legacy-ops" ;;
    E-legacy)   run_arm E-legacy   E "${ops_e}" "AXIOM_IO_SCHED_MODE=legacy-ops" ;;
    E-off)      run_arm E-off      E "${ops_e}" "AXIOM_IO_SCHED_MODE=off" ;;
    E-latency)  run_arm E-latency  E "${ops_e}" "AXIOM_IO_SCHED_MODE=latency" ;;
    E-units)    run_arm E-units    E "${ops_e}" "AXIOM_SCAN_IO_SCHED=1 AXIOM_IO_SCHED_MODE=legacy-units" ;;
    E-ops)      run_arm E-ops      E "${ops_e}" "AXIOM_SCAN_IO_SCHED=1 AXIOM_IO_SCHED_MODE=legacy-ops" ;;
    *) printf 'unknown arm %s\n' "${arm}" >&2 ;;
  esac
done
printf '[ab] %s done: %s\n' "$(now_utc)" "${summary}"
