#!/usr/bin/env bash
# Two inspected byte-identical, immutable dependency packfiles in inactive builds.
# Keep both original root paths and bytes; share only their physical inode.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make|git'; then exit 1; else [[ $? == 1 ]]; fi
receipt=$(mktemp -d /home/ubuntu/axiom-offered-dedup.20260926.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-offered-duplicate-packs.XXXXXXXX)
dedup() {
 local kept=$1 duplicate=$2 index=$3 expected=$4
 for target in "$kept" "$duplicate"; do
  [[ -f $target && ! -L $target && $(realpath -e "$target") == "$target" ]]
  [[ $(sha256sum "$target" | cut -d ' ' -f1) == "$expected" ]]
  if sudo -n fuser "$target"; then exit 1; else [[ $? == 1 ]]; fi
 done
 [[ $(stat -c '%U:%G:%a' "$kept") == "$(stat -c '%U:%G:%a' "$duplicate")" ]]
 [[ $(stat -c '%d:%i' "$kept") != "$(stat -c '%d:%i' "$duplicate")" ]]
 [[ ! -e $duplicate.offered-dedup && ! -e $backup/$index.pack ]]
 stat "$kept" "$duplicate" >> "$receipt/prior-stat.txt"
 ln -- "$kept" "$duplicate.offered-dedup"
 mv -- "$duplicate" "$backup/$index.pack"
 mv -- "$duplicate.offered-dedup" "$duplicate"
 [[ $(sha256sum "$duplicate" | cut -d ' ' -f1) == "$expected" ]]
 printf '%s  %s\n%s  %s\n' "$expected" "$kept" "$expected" "$duplicate" >> "$receipt/preserved-content.sha256"
 printf 'kept=%s duplicate=%s redundant_raw_backup=%s\n' "$kept" "$duplicate" "$backup/$index.pack" | tee -a "$receipt/dedup.log"
}
dedup /home/ubuntu/axiom-cpp/build-route-debug/_deps/nlohmann_json-src/.git/objects/pack/pack-6d8455d21c61bcb7711f5059b436807b39e5cac7.pack /home/ubuntu/axiom-cpp/build-trl-structopt-malloc/_deps/nlohmann_json-src/.git/objects/pack/pack-6d8455d21c61bcb7711f5059b436807b39e5cac7.pack 1 7df132eb7589e1e3c3299cad2b139698574e32c8bac093f33cbb05f8ca582577
dedup /home/ubuntu/axiom-cpp/build-trl-chunk-jemalloc/_deps/nlohmann_json-src/.git/objects/pack/pack-b12075ad88ce4b19aa5c1866329a39da80297365.pack /home/ubuntu/axiom-cpp/build-trl-chunk-malloc/_deps/nlohmann_json-src/.git/objects/pack/pack-b12075ad88ce4b19aa5c1866329a39da80297365.pack 2 0a78478aa447da4fd873507bc3d2cf781601c97dab7335d5a8ff9eab8f38a9f1
sha256sum --check "$receipt/preserved-content.sha256"
df -B1 /home/ubuntu
