#!/usr/bin/env bash
# One-shot lossless archive of explicit inactive, old build products.
# No source, benchmark binary, log, result or raw-device data is removed.
set -Eeuo pipefail
binaries=(
 /home/ubuntu/axiom-cpp/build-storage/test_trl_wide_retirement
 /home/ubuntu/axiom-cpp/build-storage/test_trl_widen_batch_routes
 /home/ubuntu/axiom-cpp/build-storage/test_trl_frontier_multiplicity
 /home/ubuntu/axiom-cpp/build-storage/test_trl_memory_geometry
 /home/ubuntu/axiom-cpp/build-storage/test_trl_flush_packed
 /home/ubuntu/axiom-cpp/build-storage/test_trl_memory_accounting
 /home/ubuntu/axiom-cpp/build-storage/test_flush_range_writer
 /home/ubuntu/axiom-cpp/build-storage/test_storage_pool
 /home/ubuntu/axiom-cpp/build-storage/test_runmeta_fragments
 /home/ubuntu/axiom-cpp/build-storage/test_runmeta_streaming
 /home/ubuntu/axiom-cpp/build-storage/test_streaming_short_fence
)
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench'; then exit 1; else [[ $? == 1 ]]; fi
for binary in "${binaries[@]}"; do
 [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
 [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
 file -- "$binary" | rg -q 'ELF 64-bit'
 if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-ablation-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-ablation-builds.XXXXXXXX)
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
