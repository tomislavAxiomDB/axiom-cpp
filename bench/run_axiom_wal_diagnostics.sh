#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "${repo_root}"

if [[ $# -gt 3 ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS] [EXISTING_SUITE]\n' "$0" >&2
  exit 2
fi
record_count=${1:-100000000}
threads=${2:-32}
suite_override=${3:-}
if [[ ! ${record_count} =~ ^[1-9][0-9]*$ || ! ${threads} =~ ^[1-9][0-9]*$ ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS] [EXISTING_SUITE]\n' "$0" >&2
  exit 2
fi
if [[ -n ${suite_override} && ! ${suite_override} =~ ^[A-Za-z0-9._-]+$ ]]; then
  printf 'invalid suite name: %s\n' "${suite_override}" >&2
  exit 2
fi
if (( 402653184 % threads != 0 )); then
  printf '384 MiB memtable set is not divisible by %s threads\n' "${threads}" >&2
  exit 2
fi

binary=third_party/YCSB-cpp/build-axiom/ycsb
if [[ ! -x ${binary} ]]; then
  printf 'missing executable: %s\n' "${binary}" >&2
  exit 2
fi
if ! grep -aFq '[axiom-write-stalls]' "${binary}"; then
  printf 'binary is missing WAL diagnostic instrumentation; rebuild it first\n' >&2
  exit 2
fi

suite=${suite_override:-"aws-axiom-waldiag-$(date -u +%Y%m%dT%H%M%SZ)-$$"}
manifest="bench/results/${suite}.manifest"
if [[ -f ${manifest} ]]; then
  manifest_record_count=$(awk -F= '$1 == "record_count" { print $2; exit }' "${manifest}")
  manifest_threads=$(awk -F= '$1 == "threads" { print $2; exit }' "${manifest}")
  if [[ ${manifest_record_count} != "${record_count}" || ${manifest_threads} != "${threads}" ]]; then
    printf 'suite %s was created with record_count=%s threads=%s\n' \
      "${suite}" "${manifest_record_count:-missing}" "${manifest_threads:-missing}" >&2
    exit 2
  fi
else
  mkdir -p bench/results
  printf 'suite=%s\nrecord_count=%s\nthreads=%s\n' \
    "${suite}" "${record_count}" "${threads}" > "${manifest}"
fi
printf 'suite=%s\n' "${suite}"

run_arm() {
  local arm=$1 fsync_ms=$2 disable_wal=$3 measurement=$4
  local base_tag="${suite}-${arm}"
  local candidate candidate_status complete_out=''
  local candidates=("bench/results/${base_tag}")
  shopt -s nullglob
  candidates+=(bench/results/"${base_tag}"-retry*)
  shopt -u nullglob
  for candidate in "${candidates[@]}"; do
    candidate_status="${candidate}/load-${record_count}.status"
    if [[ -f ${candidate_status} ]] &&
       grep -Fqx 'state=COMPLETE' "${candidate_status}" &&
       grep -Fqx "wal_fsync_ms=${fsync_ms}" "${candidate_status}" &&
       grep -Fqx "disable_wal=${disable_wal}" "${candidate_status}" &&
       grep -Fqx "measurement_type=${measurement}" "${candidate_status}"; then
      complete_out=${candidate}
      break
    fi
  done
  if [[ -n ${complete_out} ]]; then
    printf '\n=== SKIP arm=%s (already COMPLETE at %s) ===\n' \
      "${arm}" "${complete_out}"
    grep -E '^(state|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s|wal_fsync_ms|disable_wal|measurement_type)=' \
      "${complete_out}/load-${record_count}.status"
    return
  fi

  local tag=${base_tag}
  local out="bench/results/${tag}"
  local target="/mnt/nvme1/axiom-runs/${tag}"
  local retry=0
  while [[ -e ${out} || -e ${target} ]]; do
    retry=$((retry + 1))
    tag="${base_tag}-retry${retry}"
    out="bench/results/${tag}"
    target="/mnt/nvme1/axiom-runs/${tag}"
  done
  printf '\n=== START arm=%s fsync_ms=%s disable_wal=%s measurement=%s ===\n' \
    "${arm}" "${fsync_ms}" "${disable_wal}" "${measurement}"
  AXIOM_WAL_FSYNC_MS="${fsync_ms}" \
  AXIOM_DISABLE_WAL="${disable_wal}" \
  YCSB_MEASUREMENT_TYPE="${measurement}" \
  AXIOM_MEMTABLE_SHARDS="${threads}" \
  AXIOM_MEMTABLE_SET_BYTES=402653184 \
    bench/run_axiom_load_gate.sh "${target}" "${record_count}" "${out}" "${threads}"
  grep -E '^(state|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s|wal_fsync_ms|disable_wal|measurement_type)=' \
    "${out}/load-${record_count}.status"
  if ! grep -Fqx "${arm}=${out}" "${manifest}"; then
    printf '%s=%s\n' "${arm}" "${out}" >> "${manifest}"
  fi
}

# A-B-C-D-B-A keeps both 5ms and 50ms controls counterbalanced around the
# single diagnostic arms, limiting device drift from aliasing onto the result.
run_arm fs5_a     5  false hdrhistogram
run_arm fs50_a    50 false hdrhistogram
run_arm nowal     5  true  hdrhistogram
run_arm nohist    5  false none
run_arm fs50_b    50 false hdrhistogram
run_arm fs5_b     5  false hdrhistogram

printf '\n=== RESULTS suite=%s ===\n' "${suite}"
exec python3 bench/analyze_axiom_wal_diagnostics.py "${suite}"
