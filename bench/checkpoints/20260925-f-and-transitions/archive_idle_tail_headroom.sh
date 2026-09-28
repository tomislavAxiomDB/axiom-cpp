#!/usr/bin/env bash
# Archive only inactive August31 control-build objects; preserve source/results.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
objects=(
 /home/ubuntu/ycsb-handle-control-build/axiom-build/libaxiom_core.a
 /home/ubuntu/ycsb-handle-control-build/axiom-build/CMakeFiles/axiom_core.dir/src/trl_map.cpp.o
 /home/ubuntu/ycsb-handle-control-build/axiom-build/CMakeFiles/axiom_core.dir/src/database.cpp.o
 /home/ubuntu/ycsb-handle-control-build/axiom-build/CMakeFiles/axiom_core.dir/src/compaction.cpp.o
 /home/ubuntu/ycsb-handle-control-build/ycsb
)
receipt=$(mktemp -d /home/ubuntu/axiom-idle-tail-archive.20260926.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-idle-tail-old-objects.XXXXXXXX)
index=0
for object in "${objects[@]}"; do
 [[ -f $object && ! -L $object && $(realpath -e "$object") == "$object" ]]
 [[ ! -e $object.gz && $(stat -c %h "$object") == 1 ]]
 if sudo -n fuser "$object"; then exit 1; else [[ $? == 1 ]]; fi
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
 printf 'root_archive=%s raw_backup=%s raw_sha256=%s\n' "$object.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -B1 /home/ubuntu
