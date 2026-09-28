#!/usr/bin/env bash
# Lossless root archives, verified against exact inactive originals before move.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
receipt=$(mktemp -d /home/ubuntu/axiom-merge-headroom.20260928.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-merge-headroom.XXXXXXXX)
target=/home/ubuntu/axiom-b94-baseline/third_party/YCSB-cpp/build-axiom/axiom-build
[[ -d $target && ! -L $target && $(realpath -e "$target") == "$target" ]]
rg --files --hidden --no-ignore "$target" -0 > "$receipt/old-build-files.nul"
xargs -0 -r -n 100 bash -c 'if sudo -n fuser "$@"; then exit 1; else [[ $? == 1 ]]; fi' _ < "$receipt/old-build-files.nul"
tar --create -I 'zstd -T1 -3' --file "$receipt/old-build.tar.zst" --directory "${target%/*}" "${target##*/}"
tar --compare -I 'zstd -T1 -d' --file "$receipt/old-build.tar.zst" --directory "${target%/*}"
sha256sum "$receipt/old-build.tar.zst" > "$receipt/archives.sha256"
mv -- "$target" "$backup/old-build"
printf 'original=%s root_archive=%s redundant_uncompressed=%s\n' "$target" "$receipt/old-build.tar.zst" "$backup/old-build" >> "$receipt/restore.txt"
base=/home/ubuntu/axiom-nvme-preservation.20260918.69kpvJ
files=(nvme1-entry-metadata.nul nvme1-file-sizes.tsv archive-contents.txt archive-members.nul archive-expected-paths.txt archive-actual-paths.txt)
for name in "${files[@]}"; do
 [[ -f $base/$name && ! -L $base/$name && $(realpath -e "$base/$name") == "$base/$name" ]]
 if sudo -n fuser "$base/$name"; then exit 1; else [[ $? == 1 ]]; fi
 sha256sum "$base/$name" >> "$receipt/original-listings.sha256"
done
tar --create -I 'zstd -T1 -3' --file "$receipt/backup-listings.tar.zst" --directory "$base" "${files[@]}"
tar --compare -I 'zstd -T1 -d' --file "$receipt/backup-listings.tar.zst" --directory "$base"
sha256sum "$receipt/backup-listings.tar.zst" >> "$receipt/archives.sha256"
mkdir "$backup/backup-listings"
for name in "${files[@]}"; do
 mv -- "$base/$name" "$backup/backup-listings/$name"
 printf 'original=%s root_archive=%s redundant_uncompressed=%s\n' "$base/$name" "$receipt/backup-listings.tar.zst" "$backup/backup-listings/$name" >> "$receipt/restore.txt"
done
sha256sum --check "$receipt/archives.sha256"
printf 'receipt=%s\n' "$receipt"
df -h /home/ubuntu
