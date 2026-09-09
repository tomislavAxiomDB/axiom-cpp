#!/usr/bin/env bash
# Reproduce the verified 2026-09-09 checkpoint through the tracked launcher.
# This is a 2B LOAD-ONLY run, not a transaction-workload measurement.
# --print-command is non-mutating and does not launch calibration or YCSB.
set -euo pipefail

if (( $# > 1 )) || [[ ${1:-} != '' && ${1:-} != --print-command ]]; then
  printf 'usage: bash %s [--print-command]\n' "$0" >&2
  exit 2
fi
checkpoint_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
checkpoint_binary=${AXIOM_CHECKPOINT_YCSB:-${checkpoint_root}/build-ycsb/ycsb}
checkpoint_db_root=${AXIOM_CHECKPOINT_DB_ROOT:-/mnt/nvme1}
checkpoint_fiocal=${AXIOM_CHECKPOINT_FIOCAL_FILE:-${checkpoint_db_root}/fio_frontier_test}

# Runtime settings are explicit because both optimizations remain opt-in.
# The inherited launcher supplies the original 608 MiB memtable cap, WAL,
# background counts, sampling, calibration and guarded service lifecycle.
checkpoint_command=(
  env
  RANGE_E_REPO_ROOT="${checkpoint_root}"
  RANGE_E_YCSB="${checkpoint_binary}"
  RANGE_E_DB_ROOT="${checkpoint_db_root}"
  RANGE_E_FIOCAL_DEV_FILE="${checkpoint_fiocal}"
  RANGE_E_FIOCAL_DURATION=30
  RANGE_E_TAG=head-pace-inner-checkpoint-2b
  RANGE_E_ENGINE=axiom
  RANGE_E_RECORDS=2000000000
  RANGE_E_OPS=2000000000
  RANGE_E_THREADS=16
  RANGE_E_PHASES=load
  RANGE_E_WORKLOAD_LETTER=A
  RANGE_E_WORKLOAD="${checkpoint_root}/third_party/YCSB-cpp/workloads/axiom-turtlekv-128b"
  RANGE_E_DIST=zipfian
  RANGE_E_REUSE_DB=
  RANGE_E_FOREGROUND=false
  RANGE_E_MIN_SCAN=1
  RANGE_E_MAX_SCAN=100
  RANGE_E_MIN_FREE_GB=400
  RANGE_E_NOFILE=1048576
  RANGE_E_AXIOM_PAGE_CACHE_MB=0
  RANGE_E_AXIOM_FOLD_IDLE_MS=3000
  'RANGE_E_EXTRA_PROPS=-p axiom.fold_l0_min_runs=1'
  'RANGE_E_EXTRA_ENV=AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0 AXIOM_PHASE_TRACE=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1 AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1'
  bash "${checkpoint_root}/bench/run_ycsb_range_e.sh"
)

if [[ ${1:-} == --print-command ]]; then
  printf '%q ' "${checkpoint_command[@]}"
  printf '\n'
  exit 0
fi
exec "${checkpoint_command[@]}"
