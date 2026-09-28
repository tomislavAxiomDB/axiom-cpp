#!/usr/bin/env bash
# Lossless root-resident copy; no result/log/database changes. Raw backup is scratch.
set -Eeuo pipefail
[[ $(pgrep -xc 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench' || true) == 0 ]]
profile=/home/ubuntu/axiom-profiles/axiom-streaming-v7-2b.orxS5IpN/perf.data
[[ -f $profile && ! -L $profile && $(realpath -e "$profile") == "$profile" ]]
[[ ! -e $profile.gz ]]
if fuser "$profile"; then exit 1; else [[ $? == 1 ]]; fi
result=$(mktemp -d /home/ubuntu/axiom-profile-archive.20260924.XXXXXXXX)
hold=$(mktemp -d /mnt/nvme1/axiom-profile-raw-backup.XXXXXXXX)
before=$(sha256sum "$profile" | cut -d ' ' -f1)
gzip --fast --keep -- "$profile"
gzip --test -- "$profile.gz"
after=$(gzip --decompress --stdout -- "$profile.gz" | sha256sum | cut -d ' ' -f1)
[[ $before == "$after" && $(sha256sum "$profile" | cut -d ' ' -f1) == "$before" ]]
printf '%s  %s\n' "$before" "$profile" > "$result/raw-content.sha256"
sha256sum "$profile.gz" > "$result/compressed.sha256"
printf 'root_compressed=%s\nredundant_raw_backup=%s\nraw_sha256=%s\n' \
  "$profile.gz" "$hold/perf.data" "$before" | tee "$result/archive.log"
mv -- "$profile" "$hold/perf.data"
sha256sum --check "$result/compressed.sha256"
df -B1 /home/ubuntu
