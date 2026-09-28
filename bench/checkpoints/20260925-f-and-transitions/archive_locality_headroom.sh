#!/usr/bin/env bash
# Losslessly preserve two inactive 2026-08-18 profiles on root before new runs.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|perf'; then exit 1; else [[ $? == 1 ]]; fi
objects=(
 /home/ubuntu/axiom-cpp/bench/results/aws-splinter-profile-100m-mt24-20260818T212007Z-149849/steady-oncpu.data
 /home/ubuntu/axiom-cpp/bench/results/aws-splinter-profile-100m-mt24-20260818T212007Z-149849/transition-sched.data
)
receipt=$(mktemp -d /home/ubuntu/axiom-locality-archive.20260925.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-locality-profile-backup.XXXXXXXX)
for object in "${objects[@]}"; do
 [[ -f $object && ! -L $object && $(realpath -e "$object") == "$object" ]]
 [[ ! -e $object.gz && $(stat -c %h "$object") == 1 ]]
 if sudo -n fuser "$object"; then exit 1; else [[ $? == 1 ]]; fi
 before=$(sha256sum "$object" | cut -d ' ' -f1)
 available=$(df -B1 --output=avail /home/ubuntu | tail -1 | tr -d '[:space:]')
 [[ $available -gt 805306368 ]]
 max_archive_kib=$(((available-536870912)/1024))
 (ulimit -f "$max_archive_kib"; gzip --fast --keep -- "$object")
 gzip --test -- "$object.gz"
 after=$(gzip --decompress --stdout -- "$object.gz" | sha256sum | cut -d ' ' -f1)
 [[ $before == "$after" && $(sha256sum "$object" | cut -d ' ' -f1) == "$before" ]]
 printf '%s  %s\n' "$before" "$object" >> "$receipt/raw-content.sha256"
 sha256sum "$object.gz" >> "$receipt/compressed.sha256"
 saved=$backup/$(basename "$object")
 [[ ! -e $saved ]]
 mv -- "$object" "$saved"
 printf 'root_archive=%s raw_backup=%s raw_sha256=%s\n' "$object.gz" "$saved" "$before" | tee -a "$receipt/archive.log"
done
sha256sum --check "$receipt/compressed.sha256"
df -h /home/ubuntu
