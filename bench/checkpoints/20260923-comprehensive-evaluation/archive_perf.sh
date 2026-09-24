#!/usr/bin/env bash
# Preserve every profiling byte on root; park redundant raw copies on scratch.
set -Eeuo pipefail
[[ $(pgrep -xc 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench' || true) == 0 ]]
result=$(mktemp -d /home/ubuntu/axiom-eval-evidence-archive.20260923.XXXXXXXX)
hold=$(mktemp -d /mnt/nvme1/axiom-eval-raw-profile-copies.XXXXXXXX)
printf 'archive_root=%s\nredundant_raw_copies=%s\n' "$result" "$hold"
paths=(
 /home/ubuntu/axiom-cpp/bench/results/serious-profile-e4a2e10-20260825/LOAD-100m/AXIOM-LOAD/perf-load2.data
 /home/ubuntu/axiom-cpp/bench/results/profile-current-1b-A-20260825/perf-a-1b-early.data
 /home/ubuntu/axiom-cpp/bench/results/profile-current-1b-A-20260825/perf-a-1b-late.data
)
for source in "${paths[@]}"; do
    [[ -f $source && ! -L $source && $(realpath -e "$source") == "$source" ]]
    [[ ! -e $source.gz && ! -e $hold/${source##*/} ]]
    if fuser "$source"; then exit 1; else [[ $? == 1 ]]; fi
    before=$(sha256sum "$source" | cut -d ' ' -f1)
    size=$(stat -c %s "$source")
    gzip --fast --keep -- "$source"
    gzip --test -- "$source.gz"
    after=$(gzip --decompress --stdout -- "$source.gz" | sha256sum | cut -d ' ' -f1)
    [[ $before == "$after" && $(sha256sum "$source" | cut -d ' ' -f1) == "$before" ]]
    printf '%s  %s\n' "$before" "$source" >> "$result/raw-content.sha256"
    sha256sum "$source.gz" >> "$result/compressed.sha256"
    printf 'source=%s bytes=%s raw_sha256=%s compressed=%s raw_backup=%s\n' \
      "$source" "$size" "$before" "$source.gz" "$hold/${source##*/}" | tee -a "$result/archive.log"
    mv -- "$source" "$hold/${source##*/}"
done
sha256sum --check "$result/compressed.sha256"
df -h /
