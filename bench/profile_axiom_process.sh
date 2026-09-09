#!/usr/bin/env bash
# Observational companion owned by the tracked benchmark's systemd cgroup.
# Never signals or reconfigures the database. Its PID comes from the launcher.
set -euo pipefail
export TZ=UTC
if (( $# < 2 || $# > 4 )); then
  printf 'usage: bash %s YCSB_PID OUTPUT_DIR [FREQUENCY_HZ] [full|light]\n' "$0" >&2
  exit 2
fi
profile_target=$1
profile_out=$2
profile_frequency=${3:-49}
profile_mode=${4:-full}
profile_interval=${RANGE_E_PROFILE_INTERVAL_MS:-0}
profile_device=${RANGE_E_PROFILE_DEVICE:-nvme1n1}
[[ ${profile_mode} == full || ${profile_mode} == light ]] || exit 2
[[ ${profile_interval} =~ ^(0|[1-9][0-9]*)$ ]] || exit 2
(( profile_interval == 0 || (profile_interval >= 100 && profile_interval <= 1000) )) || exit 2
[[ ${profile_target} =~ ^[1-9][0-9]*$ && ${profile_frequency} =~ ^[1-9][0-9]*$ ]] || exit 2
(( profile_frequency <= 99 )) || exit 2
[[ $(<"/proc/${profile_target}/comm") == ycsb ]] || exit 2
profile_start=$(awk '{print $22}' "/proc/${profile_target}/stat")
mkdir -p "${profile_out}"
[[ ! -e ${profile_out}/perf.data ]] || { printf 'profile already exists\n' >&2; exit 2; }
{
  printf 'measurement_class=profiled-candidate-not-uninstrumented-baseline\n'
  printf 'profile_mode=%s\n' "${profile_mode}"
  printf 'pid=%s\nstart_ticks=%s\n' "${profile_target}" "${profile_start}"
  if [[ ${profile_mode} == full ]]; then
    printf 'frequency_hz=%s\ncall_graph=frame-pointer\n' "${profile_frequency}"
  else
    printf 'frequency_hz=0\ncall_graph=none\n'
  fi
  printf 'subsecond_interval_ms=%s\nsubsecond_device=%s\n' "${profile_interval}" "${profile_device}"
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
  printf 'started_unix_ns=%s\n' "$(date -u +%s%N)"
  readlink -f "/proc/${profile_target}/exe"
} > "${profile_out}/profile.meta"

profile_perf=(perf)
if [[ ${profile_mode} == full ]] && sudo -n perf stat -e cycles -- true >/dev/null 2>&1; then
  profile_perf=(sudo -n perf)
fi
profile_pidstat=
profile_waits=
profile_subsecond=
stop_samplers() {
  # These are our own sampler children, never the database process.
  for sampler in "${profile_pidstat}" "${profile_waits}" "${profile_subsecond}"; do
    [[ -n ${sampler} ]] || continue
    kill "${sampler}" 2>/dev/null || true
    sampler_exit=0
    wait "${sampler}" 2>/dev/null || sampler_exit=$?
    if [[ ${sampler} == "${profile_subsecond}" ]]; then
      printf 'subsecond_exit=%s\n' "${sampler_exit}" >> "${profile_out}/profile.meta"
      profile_subsecond=
    fi
  done
}
trap stop_samplers EXIT
pidstat -H -h -u -r -w -t -p "${profile_target}" 1 > "${profile_out}/pidstat.tsv" 2>&1 &
profile_pidstat=$!
(
  while [[ -r /proc/${profile_target}/stat ]] &&
        [[ $(awk '{print $22}' "/proc/${profile_target}/stat" 2>/dev/null) == "${profile_start}" ]]; do
    printf 'unix_seconds=%s\n' "$(date -u +%s.%N)"
    ps -L -p "${profile_target}" -o tid=,stat=,wchan:36=,comm= || true
    sleep 1
  done
) > "${profile_out}/thread-waits.tsv" 2>&1 &
profile_waits=$!

if (( profile_interval > 0 )); then
  python3 "$(dirname "${BASH_SOURCE[0]}")/sample_axiom_io.py" \
    "${profile_target}" "${profile_out}/io-cpu-subsecond.tsv" \
    --start-ticks "${profile_start}" --interval-ms "${profile_interval}" \
    --device "${profile_device}" > "${profile_out}/subsecond.log" 2>&1 &
  profile_subsecond=$!
fi

if [[ ${profile_mode} == light ]]; then
  # No perf mmap notifications or hardware sampling in the throughput pass.
  # The bound process wait loop owns the companion's lifetime.
  wait "${profile_waits}"
  profile_waits=
  stop_samplers
  profile_pidstat=
  printf 'finished_utc=%s\nrecord_exit=disabled\ncounter_exit=disabled\n' \
    "$(date -u +%FT%TZ)" >> "${profile_out}/profile.meta"
  exit 0
fi

# Both perf attachments exit when this process exits. FP stacks are available
# in the release build; no malloc probes or per-operation instrumentation.
"${profile_perf[@]}" stat -I 1000 -x $'\t' \
  -e task-clock,cycles,instructions,cache-references,cache-misses,context-switches \
  -p "${profile_target}" -o "${profile_out}/counters.tsv" \
  > "${profile_out}/perf-stat.log" 2>&1 &
profile_counters=$!
set +e
for profile_attempt in 1 2 3; do
  printf 'record_attempt=%s\n' "${profile_attempt}" >> "${profile_out}/profile.meta"
  "${profile_perf[@]}" record -e cycles -F "${profile_frequency}" \
    --mmap-pages 64 --call-graph fp --clockid mono --timestamp --sample-cpu \
    -p "${profile_target}" -o "${profile_out}/perf.data" \
    >> "${profile_out}/perf-record.log" 2>&1
  profile_record_exit=$?
  (( profile_record_exit == 0 || profile_attempt == 3 )) && break
  [[ -r /proc/${profile_target}/stat ]] &&
    [[ $(awk '{print $22}' "/proc/${profile_target}/stat" 2>/dev/null) == "${profile_start}" ]] || break
  # Thread creation/exit can race initial attachment. Preserve failed captures
  # and retry the same bound process; never signal or restart the database.
  mv "${profile_out}/perf.data" "${profile_out}/failed-record-${profile_attempt}.data"
done
wait "${profile_counters}"
profile_counter_exit=$?
set -e
stop_samplers
profile_pidstat=
profile_waits=
printf 'finished_utc=%s\nrecord_exit=%s\ncounter_exit=%s\n' \
  "$(date -u +%FT%TZ)" "${profile_record_exit}" "${profile_counter_exit}" >> "${profile_out}/profile.meta"
if (( ${#profile_perf[@]} > 1 )); then
  sudo -n chown "$(id -u):$(id -g)" "${profile_out}/perf.data" "${profile_out}/counters.tsv"
fi
if (( profile_record_exit != 0 )); then exit "${profile_record_exit}"; fi
"${profile_perf[@]}" report --force --stdio --no-children -g none --sort comm,dso,symbol --percent-limit 0.1 \
  -i "${profile_out}/perf.data" > "${profile_out}/cpu-self.txt"
"${profile_perf[@]}" report --force --stdio --children -g graph,0.5,caller --sort comm,dso,symbol --percent-limit 0.5 \
  -i "${profile_out}/perf.data" > "${profile_out}/cpu-callers.txt"
