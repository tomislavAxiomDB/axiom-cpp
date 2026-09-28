#!/usr/bin/env bash
# Between measurements only. Lossless root archives of exact inactive build
# artifacts, with redundant uncompressed copies on NVMe. No result deletion.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make|git'; then exit 1; else [[ $? == 1 ]]; fi
targets=(
 /home/ubuntu/axiom-cpp/build-async-prefetch/CMakeFiles
 /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/CMakeFiles
 /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/CMakeFiles
 /home/ubuntu/axiom-cpp/build-storage/CMakeFiles
 /home/ubuntu/axiom-cpp/build-natural-slab-dev/CMakeFiles
 /home/ubuntu/axiom-cpp/build-route-debug/CMakeFiles
 /home/ubuntu/axiom-cpp/build-debug/CMakeFiles
 /home/ubuntu/axiom-cpp/build-natural-slab-asan/CMakeFiles
 /home/ubuntu/axiom-cpp/build-natural-slab-tsan/CMakeFiles
 /home/ubuntu/axiom-cpp/third_party/YCSB-cpp/build-axiom-noinst-route-stripes/axiom-build
 /home/ubuntu/axiom-cpp/third_party/YCSB-cpp/build-axiom-noinst-scanstall/axiom-build
 /home/ubuntu/axiom-cpp/third_party/YCSB-cpp/build-axiom-asan-conveyor/axiom-build
)
receipt=$(mktemp -d /home/ubuntu/axiom-worker-build-archive.20260926.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-worker-old-builds.XXXXXXXX)
for target in "${targets[@]}"; do
 [[ -d $target && ! -L $target && $(realpath -e "$target") == "$target" ]]
 [[ ! -e $target.worker-archive.tar.zst ]]
 [[ -z $(find "$target" ! -type f ! -type d -print -quit) ]]
done
index=0
for target in "${targets[@]}"; do
 index=$((index+1))
 rg --files --hidden --no-ignore "$target" -0 > "$receipt/$index.files.nul"
 [[ -s $receipt/$index.files.nul ]]
 # xargs preserves the exact NUL-delimited inventory; success means an open
 # user and must abort, while fuser's normal no-user status is1.
 xargs -0 -r -n 100 bash -c 'if sudo -n fuser "$@"; then exit 1; else [[ $? == 1 ]]; fi' _ < "$receipt/$index.files.nul"
 du -sb "$target" >> "$receipt/original-sizes.txt"
 archive=$target.worker-archive.tar.zst
 tar --create -I 'zstd -T1 -3' --file "$archive" --directory "${target%/*}" "${target##*/}"
 tar --compare -I 'zstd -T1 -d' --file "$archive" --directory "${target%/*}"
 sha256sum "$archive" >> "$receipt/archives.sha256"
 mv -- "$target" "$backup/$index"
 printf 'target=%s root_archive=%s redundant_raw_backup=%s\n' "$target" "$archive" "$backup/$index" | tee -a "$receipt/result.txt"
done
sha256sum --check "$receipt/archives.sha256"
df -B1 /home/ubuntu
