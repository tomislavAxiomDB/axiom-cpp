#!/usr/bin/env bash
# Preserve inactive old generated binaries losslessly on root EBS.
set -Eeuo pipefail
binaries=(
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_coalesced_l0_flush
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_page_aligned_format
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_workload_d_visibility
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_compaction_reader_lifetime
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_wal_async_sync
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_database_nowal_rotation
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_fused_l0_promotion
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_database_scan
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_geometric_deepening
)
for binary in "${binaries[@]}"; do
 [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
 [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
 file -- "$binary" | rg -q 'ELF 64-bit'
 if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-v6-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-v6-builds.XXXXXXXX)
for binary in "${binaries[@]}"; do
 before=$(sha256sum "$binary" | cut -d ' ' -f1)
 gzip --fast --keep -- "$binary"
 gzip --test -- "$binary.gz"
 after=$(gzip --decompress --stdout -- "$binary.gz" | sha256sum | cut -d ' ' -f1)
 [[ $before == "$after" && $(sha256sum "$binary" | cut -d ' ' -f1) == "$before" ]]
 printf '%s  %s\n' "$before" "$binary" >> "$receipt/raw-content.sha256"
 sha256sum "$binary.gz" >> "$receipt/compressed.sha256"
 saved=$backup/$(basename "$binary")
 [[ ! -e $saved ]]
 mv -- "$binary" "$saved"
 printf 'root_archive=%s raw_scratch=%s raw_sha256=%s\n' "$binary.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
