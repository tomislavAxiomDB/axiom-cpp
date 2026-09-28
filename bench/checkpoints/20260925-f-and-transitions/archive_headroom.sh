#!/usr/bin/env bash
# Preserve inactive compiled objects byte-for-byte in root gzip archives.
set -Eeuo pipefail
objects=(
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/test_workload_d_visibility
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/test_bottom_epoch_crash_recovery
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/test_compaction_route_pipeline
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/CMakeFiles/axiom-cpp.dir/src/main.cpp.o
 /home/ubuntu/axiom-cpp/build-storage-ycsb/axiom-build/CMakeFiles/axiom_core.dir/src/trl_map.cpp.o
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/CMakeFiles/axiom_core.dir/src/trl_map.cpp.o
 /home/ubuntu/axiom-cpp/build-storage-ycsb/axiom-build/CMakeFiles/axiom_core.dir/src/database.cpp.o
 /home/ubuntu/axiom-cpp/build-storage-ycsb/axiom-build/CMakeFiles/axiom_core.dir/src/compaction.cpp.o
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/CMakeFiles/axiom_core.dir/src/trl_map.cpp.o
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/CMakeFiles/axiom_core.dir/src/database.cpp.o
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/CMakeFiles/axiom_core.dir/src/compaction.cpp.o
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/CMakeFiles/axiom_core.dir/src/compaction.cpp.o
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/CMakeFiles/axiom_core.dir/src/database.cpp.o
 /home/ubuntu/axiom-cpp/build-storage/CMakeFiles/axiom_core.dir/src/trl_map.cpp.o
 /home/ubuntu/axiom-cpp/build-storage/CMakeFiles/axiom_core.dir/src/database.cpp.o
 /home/ubuntu/axiom-cpp/build-storage/CMakeFiles/axiom_core.dir/src/compaction.cpp.o
 /home/ubuntu/axiom-cpp/build-storage/CMakeFiles/axiom-cpp.dir/src/main.cpp.o
)
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
for object in "${objects[@]}"; do
 [[ -f $object && ! -L $object && $(realpath -e "$object") == "$object" ]]
 [[ ! -e $object.gz && $(stat -c %h "$object") == 1 ]]
 file -- "$object" | rg -q 'ELF 64-bit'
 if fuser "$object"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-f-transition-archive.20260925.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-f-transition-old-objects.XXXXXXXX)
index=0
for object in "${objects[@]}"; do
 before=$(sha256sum "$object" | cut -d ' ' -f1)
 gzip --fast --keep -- "$object"
 gzip --test -- "$object.gz"
 after=$(gzip --decompress --stdout -- "$object.gz" | sha256sum | cut -d ' ' -f1)
 [[ $before == "$after" && $(sha256sum "$object" | cut -d ' ' -f1) == "$before" ]]
 printf '%s  %s\n' "$before" "$object" >> "$receipt/raw-content.sha256"
 sha256sum "$object.gz" >> "$receipt/compressed.sha256"
 index=$((index+1))
 saved=$backup/$index-$(basename "$object")
 [[ ! -e $saved ]]
 mv -- "$object" "$saved"
 printf 'root_archive=%s raw_scratch=%s raw_sha256=%s\n' "$object.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
