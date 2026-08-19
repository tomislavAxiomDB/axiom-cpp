#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "${repo_root}"

if [[ $# -gt 3 ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS] [EXISTING_SUITE]\n' "$0" >&2
  exit 2
fi
record_count=${1:-100000000}
threads=${2:-16}
suite_override=${3:-}
if [[ ! ${record_count} =~ ^[1-9][0-9]*$ || ! ${threads} =~ ^[1-9][0-9]*$ ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS] [EXISTING_SUITE]\n' "$0" >&2
  exit 2
fi
if [[ -n ${suite_override} && ! ${suite_override} =~ ^[A-Za-z0-9._-]+$ ]]; then
  printf 'invalid suite name: %s\n' "${suite_override}" >&2
  exit 2
fi

binary=third_party/YCSB-cpp/build-axiom/ycsb
if [[ ! -x ${binary} ]] || ! grep -aFq ' wal_max_bytes=' "${binary}"; then
  printf 'missing or stale Axiom YCSB binary; rebuild it first\n' >&2
  exit 2
fi

suite=${suite_override:-"aws-axiom-walbatch-$(date -u +%Y%m%dT%H%M%SZ)-$$"}
manifest="bench/results/${suite}.manifest"
if [[ -f ${manifest} ]]; then
  manifest_record_count=$(awk -F= '$1 == "record_count" { print $2; exit }' "${manifest}")
  manifest_threads=$(awk -F= '$1 == "threads" { print $2; exit }' "${manifest}")
  if [[ ${manifest_record_count} != "${record_count}" ||
        ${manifest_threads} != "${threads}" ]]; then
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
  local arm=$1 wal_bytes=$2 wal_entries=$3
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
       grep -Fqx "wal_max_bytes=${wal_bytes}" "${candidate_status}" &&
       grep -Fqx "wal_max_entries=${wal_entries}" "${candidate_status}"; then
      complete_out=${candidate}
      break
    fi
  done
  if [[ -n ${complete_out} ]]; then
    printf '\n=== SKIP arm=%s (already COMPLETE at %s) ===\n' \
      "${arm}" "${complete_out}"
    grep -E '^(state|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s|wal_max_bytes|wal_max_entries)=' \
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
  printf '\n=== START arm=%s wal_bytes=%s wal_entries=%s ===\n' \
    "${arm}" "${wal_bytes}" "${wal_entries}"
  AXIOM_WAL_MAX_BYTES="${wal_bytes}" \
  AXIOM_WAL_MAX_ENTRIES="${wal_entries}" \
  AXIOM_MEMTABLE_SHARDS=32 \
  AXIOM_MEMTABLE_SET_BYTES=382730240 \
  AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES=637534208 \
  AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS=4 \
  AXIOM_DELAYED_WRITE_BYTES_PER_SEC=0 \
  AXIOM_FLUSH_BACKLOG_SLOWDOWN_SETS=2 \
  AXIOM_FLUSH_BACKLOG_STOP_SETS=4 \
  AXIOM_FLUSH_SORT_THREADS=0 \
  AXIOM_PACE_COMPENSATE=1 \
    bench/run_axiom_load_gate.sh "${target}" "${record_count}" "${out}" "${threads}"
  grep -E '^(state|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s|wal_max_bytes|wal_max_entries)=' \
    "${out}/load-${record_count}.status"
  if ! grep -Fqx "${arm}=${out}" "${manifest}"; then
    printf '%s=%s\n' "${arm}" "${out}" >> "${manifest}"
  fi
}

# Counterbalanced order limits device drift from aliasing onto one threshold.
run_arm base_a  65536   1000
run_arm batch_a 1048576 16384
run_arm batch_b 1048576 16384
run_arm base_b  65536   1000

printf '\n=== RESULTS suite=%s ===\n' "${suite}"
exec python3 bench/analyze_axiom_wal_batch.py "${suite}"
