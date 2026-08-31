#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
baseline_binary=${RUNMETA_AB_BASELINE_BINARY:?set RUNMETA_AB_BASELINE_BINARY}
candidate_binary=${RUNMETA_AB_CANDIDATE_BINARY:?set RUNMETA_AB_CANDIDATE_BINARY}
records=${RUNMETA_AB_RECORDS:-400000000}
tag=${RUNMETA_AB_TAG:-$(date -u +%Y%m%dT%H%M%SZ)}
result_root=${RUNMETA_AB_RESULT_ROOT:-${repo_root}/bench/results/runmeta-fragment-ab-${records}-${tag}}
fiocal_file=${RUNMETA_AB_FIOCAL_FILE:-/mnt/nvme1/fio_frontier_test}

if pgrep -x ycsb >/dev/null || pgrep -x fio >/dev/null; then
    printf 'refusing concurrent benchmark or calibration\n' >&2
    exit 2
fi
for binary in "${baseline_binary}" "${candidate_binary}"; do
    if [[ ! -x ${binary} ]]; then
        printf 'missing benchmark binary: %s\n' "${binary}" >&2
        exit 2
    fi
done

run_arm() {
    local label=$1 binary=$2
    env \
        YCSB_POSTLOAD_FOREGROUND=true \
        YCSB_POSTLOAD_RECORDS="${records}" \
        YCSB_POSTLOAD_OPERATIONS=1 \
        YCSB_POSTLOAD_PLAN=AXIOM:A \
        YCSB_POSTLOAD_VERSION="${tag}-${label}" \
        YCSB_POSTLOAD_RESULT_DIR="${result_root}/${label}" \
        YCSB_POSTLOAD_AXIOM_BINARY="${binary}" \
        YCSB_POSTLOAD_DELETE_DATABASE_AFTER_ARM=true \
        YCSB_POSTLOAD_AXIOM_MEMORY_SAMPLE_MS=1000 \
        YCSB_POSTLOAD_AXIOM_ROUTING_SAMPLE_MS=1000 \
        YCSB_POSTLOAD_FIOCAL_DEV_FILE="${fiocal_file}" \
        YCSB_POSTLOAD_FIOCAL_DURATION=30 \
        YCSB_POSTLOAD_FIOCAL_COMBINED_DURATION=30 \
        "${repo_root}/bench/run_ycsb_400m_aligned_postload_matrix.sh"
}

mkdir -p "${result_root}"
{
    printf 'records=%s\ntag=%s\n' "${records}" "${tag}"
    printf 'baseline_binary=%s\ncandidate_binary=%s\n' \
        "${baseline_binary}" "${candidate_binary}"
    sha256sum "${baseline_binary}" "${candidate_binary}"
} > "${result_root}/run.info"

# Bracket the candidate with identical baseline binaries so device drift is a
# measured quantity rather than an assumed monotonic trend.
run_arm baseline-before "${baseline_binary}"
run_arm candidate "${candidate_binary}"
run_arm baseline-after "${baseline_binary}"

printf 'COMPLETE result_root=%s\n' "${result_root}"
