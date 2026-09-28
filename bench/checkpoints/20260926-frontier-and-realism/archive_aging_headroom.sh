#!/usr/bin/env bash
# Preserve historic results losslessly on EBS before relocating raw copies.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom|rocks|splinter|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
target=/home/ubuntu/axiom-cpp/bench/results
archive=/home/ubuntu/axiom-cpp/bench/results.aging-archive.20260927.v2.tar.zst
[[ -d $target && ! -L $target && $(realpath -e "$target") == "$target" && ! -e $archive ]]
receipt=$(mktemp -d /home/ubuntu/axiom-aging-headroom.20260927.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-aging-historical-results.XXXXXXXX)
rg --files --hidden --no-ignore "$target" -0 > "$receipt/files.nul"
[[ -s $receipt/files.nul ]]
xargs -0 -r -n 100 bash -c 'if sudo -n fuser "$@"; then exit 1; else [[ $? == 1 ]]; fi' _ < "$receipt/files.nul"
du -sb "$target" > "$receipt/original-size.txt"
sudo -n tar --create -I 'zstd -T1 -3' --file "$archive" --directory /home/ubuntu/axiom-cpp/bench results
sudo -n tar --compare -I 'zstd -T1 -d' --file "$archive" --directory /home/ubuntu/axiom-cpp/bench
sha256sum "$archive" > "$receipt/archive.sha256"
sha256sum --check "$receipt/archive.sha256"
sudo -n mv -- "$target" "$backup/results"
printf 'original=%s\nroot_archive=%s\nredundant_raw_copy=%s\nrestore=tar -xf ROOT_ARCHIVE -C /home/ubuntu/axiom-cpp/bench\n' "$target" "$archive" "$backup/results" | tee "$receipt/result.txt"
df -B1 /home/ubuntu
