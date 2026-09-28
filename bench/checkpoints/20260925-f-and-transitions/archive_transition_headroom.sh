#!/usr/bin/env bash
# Preserve inactive compiled artifacts byte-for-byte on root; run after F only.
set -Eeuo pipefail
here=${BASH_SOURCE[0]%/*}
python3 -B -c 'import sys; sys.path.insert(0,sys.argv[1]); import build_phases; build_phases.no_measurement()' "$here"
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
objects=(
 /home/ubuntu/axiom-cpp/third_party/YCSB-cpp/build-axiom-asan-conveyor/ycsb
 /home/ubuntu/axiom-cpp/third_party/YCSB-cpp/build-rocks-jemalloc/ycsb
 /home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-install/lib/librocksdb.a
)
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
for object in "${objects[@]}"; do
 [[ -f $object && ! -L $object && $(realpath -e "$object") == "$object" ]]
 [[ ! -e $object.gz && $(stat -c %h "$object") == 1 ]]
 file -- "$object" | rg -q 'ELF 64-bit|current ar archive'
 if fuser "$object"; then exit 1; else [[ $? == 1 ]]; fi
done
receipt=$(mktemp -d /home/ubuntu/axiom-transition-archive.20260925.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-transition-old-binaries.XXXXXXXX)
index=0
for object in "${objects[@]}"; do
 before=$(sha256sum "$object" | cut -d ' ' -f1)
 available=$(df -B1 --output=avail /home/ubuntu | tail -1 | tr -d '[:space:]')
 [[ $available -gt 805306368 ]]
 # Refuse to consume the final 512MiB even if a supposedly compressible object
 # surprises us. A failed compression leaves the original untouched.
 max_archive_kib=$(((available-536870912)/1024))
 (ulimit -f "$max_archive_kib"; gzip --fast --keep -- "$object")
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
