#!/usr/bin/env bash
# Lossless root-resident preservation of inactive, generated old test binaries.
set -Eeuo pipefail
binaries=(
    /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_bottom_epoch_crash_recovery
    /home/ubuntu/axiom-cpp/build-natural-slab-tsan/test_bottom_epoch_crash_recovery
    /home/ubuntu/axiom-cpp/build-route-debug/test_compaction_route_pipeline
    /home/ubuntu/axiom-cpp/build-route-debug/test_bottom_epoch_crash_recovery
    /home/ubuntu/axiom-cpp/build-debug/test_bottom_epoch_crash_recovery
)
for binary in "${binaries[@]}"; do
    [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
    [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
    file -- "$binary" | rg -q 'ELF 64-bit'
    if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-endpoint-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-endpoint-builds.XXXXXXXX)
for binary in "${binaries[@]}"; do
    before=$(sha256sum "$binary" | cut -d ' ' -f1)
    gzip --fast --keep -- "$binary"
    gzip --test -- "$binary.gz"
    after=$(gzip --decompress --stdout -- "$binary.gz" | sha256sum | cut -d ' ' -f1)
    [[ $before == "$after" && $(sha256sum "$binary" | cut -d ' ' -f1) == "$before" ]]
    printf '%s  %s\n' "$before" "$binary" >> "$receipt/raw-content.sha256"
    sha256sum "$binary.gz" >> "$receipt/compressed.sha256"
    saved=$backup/$(basename "$(dirname "$binary")")-$(basename "$binary")
    [[ ! -e $saved ]]
    mv -- "$binary" "$saved"
    printf 'root_archive=%s raw_scratch=%s raw_sha256=%s\n' \
        "$binary.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
