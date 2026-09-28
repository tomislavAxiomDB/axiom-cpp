#!/usr/bin/env bash
# Preserve old generated binaries losslessly on root; retain raw scratch too.
# Explicit paths only. No source, database, benchmark result, or log mutation.
set -Eeuo pipefail
build=/home/ubuntu/axiom-cpp/build-natural-slab-asan
names=(test_bottom_epoch_crash_recovery test_compaction_route_pipeline test_trl_governor_freeze test_trl_frontier_multiplicity)
for name in "${names[@]}"; do
    binary=$build/$name
    [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
    [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
    file -- "$binary" | rg -q 'ELF 64-bit'
    if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-build-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-build-binaries.XXXXXXXX)
for name in "${names[@]}"; do
    binary=$build/$name
    before=$(sha256sum "$binary" | cut -d ' ' -f1)
    gzip --fast --keep -- "$binary"
    gzip --test -- "$binary.gz"
    after=$(gzip --decompress --stdout -- "$binary.gz" | sha256sum | cut -d ' ' -f1)
    [[ $before == "$after" && $(sha256sum "$binary" | cut -d ' ' -f1) == "$before" ]]
    printf '%s  %s\n' "$before" "$binary" >> "$receipt/raw-content.sha256"
    sha256sum "$binary.gz" >> "$receipt/compressed.sha256"
    mv -- "$binary" "$backup/$name"
    printf 'root_archive=%s raw_scratch=%s raw_sha256=%s\n' \
        "$binary.gz" "$backup/$name" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
