#!/usr/bin/env bash
# One-shot lossless archive of explicit inactive build products, not evidence.
set -Eeuo pipefail
binaries=(
 /home/ubuntu/axiom-cpp/build-storage/axiom-cpp
 /home/ubuntu/axiom-cpp/build-storage/test_database_scan
 /home/ubuntu/axiom-cpp/build-storage/test_preterminal_fold
 /home/ubuntu/axiom-cpp/build-storage/test_upper_cohort_fusion
 /home/ubuntu/axiom-cpp/build-storage/test_database_pool
 /home/ubuntu/axiom-cpp/build-storage/test_uring_eintr
 /home/ubuntu/axiom-cpp/build-storage/test_parallel_flush
 /home/ubuntu/axiom-cpp/build-storage/test_bottom_epoch_crash_recovery
 /home/ubuntu/axiom-cpp/build-storage/test_compaction_reader_lifetime
 /home/ubuntu/axiom-cpp/build-storage/test_wal_async_sync
 /home/ubuntu/axiom-cpp/build-storage/test_flush_pipeline
 /home/ubuntu/axiom-cpp/build-storage/test_runmeta_compat_buffer
 /home/ubuntu/axiom-cpp/build-storage/test_compaction_route_pipeline
 /home/ubuntu/axiom-cpp/build-storage/test_trl_governor_freeze
 /home/ubuntu/axiom-cpp/build-storage/test_trl_lazy_widen
 /home/ubuntu/axiom-cpp/build-storage/test_trl_flush_lazy_batch
)
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench'; then exit 1; else [[ $? == 1 ]]; fi
for binary in "${binaries[@]}"; do
 [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
 [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
 file -- "$binary" | rg -q 'ELF 64-bit'
 if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-runtime-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-runtime-builds.XXXXXXXX)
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
