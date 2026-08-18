#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "${repo_root}"

record_count=${1:-100000000}
threads=${2:-32}
if [[ ! ${record_count} =~ ^[1-9][0-9]*$ || ! ${threads} =~ ^[1-9][0-9]*$ ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS]\n' "$0" >&2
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

suite="aws-axiom-waldiag-$(date -u +%Y%m%dT%H%M%SZ)-$$"
manifest="bench/results/${suite}.manifest"
printf 'suite=%s\nrecord_count=%s\nthreads=%s\n' \
  "${suite}" "${record_count}" "${threads}" > "${manifest}"
printf 'suite=%s\n' "${suite}"

run_arm() {
  local arm=$1 fsync_ms=$2 disable_wal=$3 measurement=$4
  local tag="${suite}-${arm}"
  local out="bench/results/${tag}"
  local target="/mnt/nvme1/axiom-runs/${tag}"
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
  printf '%s=%s\n' "${arm}" "${out}" >> "${manifest}"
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
