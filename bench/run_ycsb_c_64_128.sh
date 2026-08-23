#!/usr/bin/env bash
set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
series=${YCSB_C_SERIES:-20260821T034200Z}

for threads in 64 128; do
  point=c${threads}-fresh-${series}
  target=/mnt/nvme1/axiom-runs/ycsb-${point}
  printf '[series-start] threads=%s utc=%s\n' "${threads}" "$(date -u +%FT%TZ)"
  env YCSB_SWEEP_VERSION="${point}" \
    YCSB_SWEEP_RESULT_DIR="${repo_root}/bench/results/ycsb-${point}" \
    YCSB_SWEEP_DB="${target}" \
    YCSB_SWEEP_THREADS="${threads}" YCSB_SWEEP_OPERATIONS=20000000 \
    YCSB_SWEEP_FRESH_LOAD=1 \
    "${repo_root}/bench/run_ycsb_c_thread_sweep.sh" || exit $?
  case "${target}" in
    /mnt/nvme1/axiom-runs/ycsb-c64-fresh-${series}|\
    /mnt/nvme1/axiom-runs/ycsb-c128-fresh-${series})
      find "${target}" -depth -delete
      ;;
    *)
      printf '[series-failed] refusing unexpected cleanup target=%s\n' "${target}"
      exit 2
      ;;
  esac
  printf '[series-reclaimed] threads=%s target=%s utc=%s\n' \
    "${threads}" "${target}" "$(date -u +%FT%TZ)"
  printf '[series-finish] threads=%s utc=%s\n' "${threads}" "$(date -u +%FT%TZ)"
done

printf '[series-complete] series=%s utc=%s\n' "${series}" "$(date -u +%FT%TZ)"
