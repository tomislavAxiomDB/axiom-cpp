#!/usr/bin/env bash
# Recoverable relocation only after a byte/metadata-verified archive on root.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make'; then
    exit 1
else
    [[ $? == 1 ]]
fi
receipt=$(mktemp -d /home/ubuntu/axiom-mode-headroom.20260928.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-mode-headroom.XXXXXXXX)
for target in /home/ubuntu/axiom-cpp/build-async-prefetch /home/ubuntu/axiom-cpp/build-route-debug; do
    [[ -d $target && ! -L $target && $(realpath -e "$target") == "$target" ]]
    name=${target##*/}
    rg --files --hidden --no-ignore "$target" -0 > "$receipt/$name.files.nul"
    xargs -0 -r -n 100 bash -c 'if sudo -n fuser "$@"; then exit 1; else [[ $? == 1 ]]; fi' _ < "$receipt/$name.files.nul"
    # Size/verify on scratch first: the earlier direct-to-root attempt exhausted
    # root before any original was moved. Never depend on predicted compression.
    tar --create -I 'zstd -T1 -3' --file "$backup/$name.tar.zst" --directory "${target%/*}" "$name"
    tar --compare -I 'zstd -T1 -d' --file "$backup/$name.tar.zst" --directory "${target%/*}"
    archive_bytes=$(stat -c %s "$backup/$name.tar.zst")
    available_bytes=$(df -B1 --output=avail /home/ubuntu | tail -1)
    (( archive_bytes + 134217728 < available_bytes ))
    cp --reflink=never --preserve=mode,timestamps "$backup/$name.tar.zst" "$receipt/$name.tar.zst"
    cmp -- "$backup/$name.tar.zst" "$receipt/$name.tar.zst"
    sync -f "$receipt/$name.tar.zst"
    tar --compare -I 'zstd -T1 -d' --file "$receipt/$name.tar.zst" --directory "${target%/*}"
    sha256sum "$receipt/$name.tar.zst" >> "$receipt/archives.sha256"
    mv -- "$target" "$backup/$name"
    printf 'original=%s root_archive=%s redundant_uncompressed=%s\n' "$target" "$receipt/$name.tar.zst" "$backup/$name" >> "$receipt/restore.txt"
done
sha256sum --check "$receipt/archives.sha256"
printf 'receipt=%s\n' "$receipt"
df -h /home/ubuntu
