#!/usr/bin/env bash
# Candidate only. V21 (e45c02b), including exact-K lookahead and weighted readers,
# is the verified baseline; reuse its completed 2B run, not a replacement control.
set -euo pipefail
stream_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
case ${1:-} in
  gate) stream_records=100000000; stream_ops=1000000; stream_phases='load run'; stream_workload=E; stream_free=40 ;;
  # V19 exhausted442GiB before completing2B. Keep that observed peak plus headroom.
  2b) stream_records=2000000000; stream_ops=2000000000; stream_phases=load; stream_workload=A; stream_free=600 ;;
  *) printf 'usage: bash %s gate|2b\n' "$0" >&2; exit 2 ;;
esac
stream_fiocal=/mnt/nvme1/fio_frontier_test
# The existing 100M checkpoint gate also omitted calibration. Short correctness
# gates reuse the surrounding disk calibration; representative 2B runs retain
# full pre/post calibration.
if [[ $1 == gate ]]; then stream_fiocal="${stream_root}/.disabled-gate-fiocal"; fi
stream_extra_env='AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1 AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1 AXIOM_ROUTE_STREAMING=1'
stream_extra_env+=" AXIOM_PHASE_TRACE=${AXIOM_STREAMING_PROFILE:-0}"
case ${AXIOM_STREAMING_FUSE_UPPER_COHORTS:-0} in
  0|1) ;;
  *) printf 'AXIOM_STREAMING_FUSE_UPPER_COHORTS must be 0 or 1\n' >&2; exit 2 ;;
esac
stream_extra_env+=" AXIOM_FUSE_UPPER_COHORTS=${AXIOM_STREAMING_FUSE_UPPER_COHORTS:-0}"
case ${AXIOM_STREAMING_EXACT_COHORT_CARRY:-0} in
  0|1) ;;
  *) printf 'AXIOM_STREAMING_EXACT_COHORT_CARRY must be 0 or 1\n' >&2; exit 2 ;;
esac
if [[ ${AXIOM_STREAMING_EXACT_COHORT_CARRY:-0} == 1 && ${AXIOM_STREAMING_FUSE_UPPER_COHORTS:-0} == 1 ]]; then
  printf 'Select exact-K carry or full+full fusion, not both\n' >&2; exit 2
fi
stream_extra_env+=" AXIOM_EXACT_COHORT_CARRY=${AXIOM_STREAMING_EXACT_COHORT_CARRY:-0}"
exec env \
  RANGE_E_REPO_ROOT="${stream_root}" \
  RANGE_E_YCSB="${AXIOM_STREAMING_YCSB:-${stream_root}/build-ycsb/ycsb}" \
  RANGE_E_TAG="${AXIOM_STREAMING_TAG:-streaming-v1-${1}}" \
  RANGE_E_ENGINE=axiom \
  RANGE_E_RECORDS="${stream_records}" \
  RANGE_E_OPS="${stream_ops}" \
  RANGE_E_THREADS=16 \
  RANGE_E_PHASES="${stream_phases}" \
  RANGE_E_WORKLOAD_LETTER="${stream_workload}" \
  RANGE_E_WORKLOAD="${stream_root}/third_party/YCSB-cpp/workloads/axiom-turtlekv-128b" \
  RANGE_E_DIST=zipfian \
  RANGE_E_REUSE_DB= \
  RANGE_E_FOREGROUND=false \
  RANGE_E_MIN_FREE_GB="${stream_free}" \
  RANGE_E_FIOCAL_DURATION=30 \
  RANGE_E_FIOCAL_DEV_FILE="${stream_fiocal}" \
  RANGE_E_NOFILE=1048576 \
  RANGE_E_AXIOM_PAGE_CACHE_MB=0 \
  RANGE_E_AXIOM_FOLD_IDLE_MS=3000 \
  'RANGE_E_EXTRA_PROPS=-p axiom.fold_l0_min_runs=1' \
  RANGE_E_EXTRA_ENV="${stream_extra_env}" \
  bash "${stream_root}/bench/run_ycsb_range_e.sh"
