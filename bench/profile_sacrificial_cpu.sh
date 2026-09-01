#!/usr/bin/env bash
set -euo pipefail

if (( $# < 3 || $# > 4 )); then
  printf 'usage: %s PID OUTPUT_DIR SECONDS [FREQUENCY_HZ]\n' "$0" >&2
  exit 2
fi

target_pid=$1
output_dir=$2
duration=$3
frequency=${4:-49}

case ${target_pid}:${duration}:${frequency} in
  *[!0-9:]*) printf 'pid, seconds, and frequency must be integers\n' >&2; exit 2 ;;
esac
if (( duration < 1 || duration > 60 || frequency < 1 || frequency > 99 )); then
  printf 'bounded profile requires seconds in [1,60] and frequency in [1,99]\n' >&2
  exit 2
fi
if [[ ! -r /proc/${target_pid}/status ]]; then
  printf 'target process is unavailable: %s\n' "${target_pid}" >&2
  exit 2
fi

mkdir -p "${output_dir}"
{
  printf 'measurement_valid=0\n'
  printf 'reason=sampled-cpu-profile\n'
  printf 'target_pid=%s\nseconds=%s\nfrequency_hz=%s\n' \
    "${target_pid}" "${duration}" "${frequency}"
  printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
} > "${output_dir}/PROFILED_RUN_NOT_A_BASELINE"

# Sampling CPU cycles is bounded and does not place a probe on malloc/free or
# another per-operation hot path. The surrounding run remains explicitly
# ineligible as a throughput baseline; use it only to locate CPU work.
perf record --quiet --event cycles:u --freq "${frequency}" \
  --call-graph dwarf,8192 --pid "${target_pid}" \
  --output "${output_dir}/perf.data" -- sleep "${duration}"
perf report --stdio --no-children --percent-limit 0.25 \
  --input "${output_dir}/perf.data" > "${output_dir}/perf-flat.txt"
