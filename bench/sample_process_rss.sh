#!/usr/bin/env bash
set -uo pipefail

pid=${1:-}
output=${2:-}
interval_ms=${3:-250}
peak_prefix=${4:-}
peak_min_delta_kib=${AXIOM_FAST_RSS_PEAK_MIN_DELTA_KIB:-16384}
peak_max_interval_ms=${AXIOM_FAST_RSS_PEAK_MAX_INTERVAL_MS:-5000}

case ${pid} in
  ''|*[!0-9]*) printf 'invalid process id: %s\n' "${pid}" >&2; exit 2 ;;
esac
case ${interval_ms} in
  ''|*[!0-9]*) printf 'invalid RSS sample interval: %s\n' "${interval_ms}" >&2; exit 2 ;;
esac
case ${peak_min_delta_kib} in
  ''|*[!0-9]*) printf 'invalid peak snapshot RSS delta: %s\n' "${peak_min_delta_kib}" >&2; exit 2 ;;
esac
case ${peak_max_interval_ms} in
  ''|*[!0-9]*) printf 'invalid peak snapshot interval: %s\n' "${peak_max_interval_ms}" >&2; exit 2 ;;
esac
if (( pid == 0 || interval_ms == 0 )); then
  printf 'process id and RSS sample interval must be positive\n' >&2
  exit 2
fi
if [[ -z ${output} || -e ${output} ]]; then
  printf 'RSS sample output must be a fresh path: %s\n' "${output}" >&2
  exit 2
fi
if [[ ! -d $(dirname "${output}") ]]; then
  printf 'RSS sample output directory does not exist: %s\n' "${output}" >&2
  exit 2
fi
if [[ -n ${peak_prefix} ]]; then
  if [[ ! -d $(dirname "${peak_prefix}") ]]; then
    printf 'peak snapshot output directory does not exist: %s\n' "${peak_prefix}" >&2
    exit 2
  fi
  for suffix in smaps status-before status-after meta; do
    if [[ -e ${peak_prefix}.${suffix} ]]; then
      printf 'peak snapshot output must be fresh: %s\n' \
        "${peak_prefix}.${suffix}" >&2
      exit 2
    fi
  done
fi

printf -v sleep_seconds '%d.%03d' \
  "$((interval_ms / 1000))" "$((interval_ms % 1000))"

start_realtime=${EPOCHREALTIME}
start_seconds=${start_realtime%.*}
start_fraction=${start_realtime#*.}
start_us=$((10#${start_seconds} * 1000000 + 10#${start_fraction}))
sequence=0
max_observed_rss_kib=0
peak_snapshot_rss_kib=0
peak_snapshot_us=0

cleanup_peak_temporaries() {
  [[ -z ${peak_prefix} ]] && return
  rm -f -- "${peak_prefix}.smaps.tmp.$$" \
    "${peak_prefix}.status-before.tmp.$$" \
    "${peak_prefix}.status-after.tmp.$$" \
    "${peak_prefix}.meta.tmp.$$"
}
trap cleanup_peak_temporaries EXIT

capture_peak_snapshot() {
  local observed_rss_kib=$1 observed_hwm_kib=$2 observed_us=$3 observed_sequence=$4
  local captured_us capture_realtime capture_seconds capture_fraction
  cp "/proc/${pid}/status" "${peak_prefix}.status-before.tmp.$$" 2>/dev/null || return 1
  cp "/proc/${pid}/smaps" "${peak_prefix}.smaps.tmp.$$" 2>/dev/null || return 1
  cp "/proc/${pid}/status" "${peak_prefix}.status-after.tmp.$$" 2>/dev/null || return 1
  capture_realtime=${EPOCHREALTIME}
  capture_seconds=${capture_realtime%.*}
  capture_fraction=${capture_realtime#*.}
  captured_us=$((10#${capture_seconds} * 1000000 + 10#${capture_fraction}))
  {
    printf 'pid=%s\nsequence=%s\nobserved_unix_us=%s\ncaptured_unix_us=%s\n' \
      "${pid}" "${observed_sequence}" "${observed_us}" "${captured_us}"
    printf 'observed_vmrss_kib=%s\nobserved_vmhwm_kib=%s\n' \
      "${observed_rss_kib}" "${observed_hwm_kib}"
    printf 'capture_delay_us=%s\npeak_min_delta_kib=%s\npeak_max_interval_ms=%s\n' \
      "$((captured_us - observed_us))" "${peak_min_delta_kib}" \
      "${peak_max_interval_ms}"
  } > "${peak_prefix}.meta.tmp.$$"
  mv -f -- "${peak_prefix}.smaps.tmp.$$" "${peak_prefix}.smaps"
  mv -f -- "${peak_prefix}.status-before.tmp.$$" \
    "${peak_prefix}.status-before"
  mv -f -- "${peak_prefix}.status-after.tmp.$$" \
    "${peak_prefix}.status-after"
  mv -f -- "${peak_prefix}.meta.tmp.$$" "${peak_prefix}.meta"
}

{
  printf 'sequence\tunix_us\telapsed_ms\tcapture_us\tpid\tvmrss_kib\tvmhwm_kib\trssanon_kib\trssfile_kib\trssshmem_kib\n'
  while [[ -r /proc/${pid}/status ]]; do
    sample_realtime=${EPOCHREALTIME}
    sample_seconds=${sample_realtime%.*}
    sample_fraction=${sample_realtime#*.}
    sample_us=$((10#${sample_seconds} * 1000000 + 10#${sample_fraction}))
    vmrss_kib=
    vmhwm_kib=
    rssanon_kib=
    rssfile_kib=
    rssshmem_kib=
    while read -r field value _; do
      case ${field} in
        VmRSS:) vmrss_kib=${value} ;;
        VmHWM:) vmhwm_kib=${value} ;;
        RssAnon:) rssanon_kib=${value} ;;
        RssFile:) rssfile_kib=${value} ;;
        RssShmem:) rssshmem_kib=${value} ;;
      esac
    done < "/proc/${pid}/status" 2>/dev/null || true
    [[ -z ${vmrss_kib} || -z ${vmhwm_kib} ]] && break

    capture_realtime=${EPOCHREALTIME}
    capture_seconds=${capture_realtime%.*}
    capture_fraction=${capture_realtime#*.}
    capture_us=$((10#${capture_seconds} * 1000000 + 10#${capture_fraction} - sample_us))
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "${sequence}" "${sample_us}" "$(((sample_us - start_us) / 1000))" \
      "${capture_us}" "${pid}" "${vmrss_kib}" "${vmhwm_kib}" \
      "${rssanon_kib:-0}" "${rssfile_kib:-0}" "${rssshmem_kib:-0}"
    if (( vmrss_kib > max_observed_rss_kib )); then
      max_observed_rss_kib=${vmrss_kib}
    fi
    if [[ -n ${peak_prefix} ]] && (( vmrss_kib >= max_observed_rss_kib )); then
      snapshot_due=0
      if (( peak_snapshot_rss_kib == 0 ||
            vmrss_kib >= peak_snapshot_rss_kib + peak_min_delta_kib ||
            sample_us >= peak_snapshot_us + peak_max_interval_ms * 1000 )); then
        snapshot_due=1
      fi
      if (( snapshot_due == 1 )) && capture_peak_snapshot \
          "${vmrss_kib}" "${vmhwm_kib}" "${sample_us}" "${sequence}"; then
        peak_snapshot_rss_kib=${vmrss_kib}
        peak_snapshot_us=${sample_us}
      fi
    fi
    sequence=$((sequence + 1))
    sleep "${sleep_seconds}"
  done
} > "${output}"
