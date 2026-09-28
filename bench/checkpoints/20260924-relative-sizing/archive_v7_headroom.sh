#!/usr/bin/env bash
# Preserve only these resolved inactive generated binaries, losslessly on EBS.
set -Eeuo pipefail
binaries=(
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/axiom-cpp
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_compaction_route_pipeline
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_flush_pipeline
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_frontier_multiplicity
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_governor_freeze
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_lazy_widen
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_memory_accounting
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_memory_geometry
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_wide_retirement
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/test_trl_widen_batch_routes
)
for binary in "${binaries[@]}"; do
 [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
 [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
 file -- "$binary" | rg -q 'ELF 64-bit'
 if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-v7-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-v7-builds.XXXXXXXX)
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
