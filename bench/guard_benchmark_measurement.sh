#!/usr/bin/env bash
set -uo pipefail

if (( $# < 2 || $# > 3 )); then
  printf 'usage: %s PID STATUS_PATH [POLL_SECONDS]\n' "$0" >&2
  exit 2
fi

target_pid=$1
status_path=$2
poll_seconds=${3:-5}

case ${target_pid} in
  ''|*[!0-9]*) printf 'invalid pid: %s\n' "${target_pid}" >&2; exit 2 ;;
esac

if [[ ! -r /proc/${target_pid}/status ]]; then
  printf 'target process is unavailable: %s\n' "${target_pid}" >&2
  exit 2
fi

mkdir -p "$(dirname "${status_path}")"
events_path=${status_path}.events.tsv
printf 'unix_ms\treason\tdetail\n' > "${events_path}"

write_status() {
  local state=$1 detail=$2
  local temporary=${status_path}.tmp.$$
  {
    printf 'state=%s\n' "${state}"
    printf 'target_pid=%s\n' "${target_pid}"
    printf 'updated_utc=%s\n' "$(date -u +%FT%TZ)"
    printf 'detail=%s\n' "${detail}"
    printf 'events=%s\n' "${events_path}"
  } > "${temporary}"
  mv "${temporary}" "${status_path}"
}

find_intrusive_processes() {
  ps -eo pid=,comm=,args= | awk -v self="$$" '
    $1 == self { next }
    $2 ~ /^(bpftrace|heaptrack|valgrind|strace|ltrace|gdb|gdbserver|lldb|offcputime|profile-bpfcc|funccount|memleak)$/ {
      printf "%s%s:%s", separator, $1, $2
      separator=",";
      next
    }
    $2 == "perf" && $0 ~ /perf[[:space:]]+(record|trace|mem)([[:space:]]|$)/ {
      printf "%s%s:%s", separator, $1, "perf-intrusive"
      separator=",";
    }
  '
}

measurement_valid=1
first_detail=none
write_status VALID none

while [[ -r /proc/${target_pid}/status ]]; do
  tracer_pid=$(awk '/^TracerPid:/ {print $2}' "/proc/${target_pid}/status" \
    2>/dev/null)
  intrusive=$(find_intrusive_processes)
  reason=
  detail=
  if [[ -n ${tracer_pid} && ${tracer_pid} != 0 ]]; then
    reason=ptrace-attached
    detail=tracer-pid:${tracer_pid}
  fi
  if [[ -n ${intrusive} ]]; then
    if [[ -n ${reason} ]]; then
      reason=${reason},intrusive-profiler
      detail=${detail},${intrusive}
    else
      reason=intrusive-profiler
      detail=${intrusive}
    fi
  fi
  if [[ -n ${reason} ]]; then
    printf '%s\t%s\t%s\n' "$(date +%s%3N)" "${reason}" "${detail}" \
      >> "${events_path}"
    if (( measurement_valid )); then
      measurement_valid=0
      first_detail=${reason}:${detail}
      write_status INVALID "${first_detail}"
    fi
  fi
  sleep "${poll_seconds}"
done

if (( measurement_valid )); then
  write_status VALID_COMPLETE none
  exit 0
fi
write_status INVALID_COMPLETE "${first_detail}"
exit 3
