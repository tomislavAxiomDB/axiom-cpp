#!/usr/bin/env bash
# Explicit inactive generated targets; root EBS retains verified full contents.
set -Eeuo pipefail
binaries=(
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_memory_geometry
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_governor_freeze
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_compaction_route_pipeline
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_wide_retirement
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_coalesced_l0_flush
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_frontier_multiplicity
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_page_aligned_format
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_bottom_epoch_crash_recovery
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_workload_d_visibility
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_flush_pipeline
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_compaction_reader_lifetime
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_wal_async_sync
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_database_nowal_rotation
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_fused_l0_promotion
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_widen_batch_routes
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_trl_lazy_widen
 /home/ubuntu/axiom-cpp/build-async-prefetch/axiom-cpp
 /home/ubuntu/axiom-cpp/build-async-prefetch/test_geometric_deepening
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_memory_geometry
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_governor_freeze
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_compaction_route_pipeline
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_wide_retirement
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_coalesced_l0_flush
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_frontier_multiplicity
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_page_aligned_format
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_bottom_epoch_crash_recovery
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_workload_d_visibility
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_flush_pipeline
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_compaction_reader_lifetime
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_wal_async_sync
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_database_nowal_rotation
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_fused_l0_promotion
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_widen_batch_routes
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_trl_lazy_widen
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/axiom-cpp
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/test_geometric_deepening
)
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench'; then exit 1; else [[ $? == 1 ]]; fi
for binary in "${binaries[@]}"; do
 [[ -f $binary && ! -L $binary && $(realpath -e "$binary") == "$binary" ]]
 [[ ! -e $binary.gz && $(stat -c %h "$binary") == 1 ]]
 file -- "$binary" | rg -q 'ELF 64-bit'
 if fuser "$binary"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-pressure-binary-archive.20260924.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-pressure-builds.XXXXXXXX)
for binary in "${binaries[@]}"; do
 before=$(sha256sum "$binary" | cut -d ' ' -f1)
 gzip --fast --keep -- "$binary"
 gzip --test -- "$binary.gz"
 after=$(gzip --decompress --stdout -- "$binary.gz" | sha256sum | cut -d ' ' -f1)
 [[ $before == "$after" && $(sha256sum "$binary" | cut -d ' ' -f1) == "$before" ]]
 printf '%s  %s\n' "$before" "$binary" >> "$receipt/raw-content.sha256"
 sha256sum "$binary.gz" >> "$receipt/compressed.sha256"
 saved=$backup/$(basename "$(dirname "$binary")")--$(basename "$binary")
 [[ ! -e $saved ]]
 mv -- "$binary" "$saved"
 printf 'root_archive=%s raw_scratch=%s raw_sha256=%s\n' "$binary.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
