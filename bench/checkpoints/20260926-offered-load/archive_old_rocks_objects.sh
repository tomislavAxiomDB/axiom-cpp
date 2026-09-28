#!/usr/bin/env bash
# Between measurements ONLY. Preserve an inactive August30 compiled-object tree
# losslessly on root; source, native libraries, logs and results are untouched.
set -Eeuo pipefail
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|cc1plus|ninja|make'; then exit 1; else [[ $? == 1 ]]; fi
object=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-build/CMakeFiles/rocksdb.dir
parent=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-build/CMakeFiles
archive=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-build/CMakeFiles/rocksdb.dir.tar.gz
[[ -d $object && ! -L $object && $(realpath -e "$object") == "$object" ]]
[[ ! -e $archive ]]
receipt=$(mktemp -d /home/ubuntu/axiom-offered-object-archive.20260926.XXXXXXXX)
backup=$(mktemp -d /mnt/nvme1/axiom-old-rocks-objects.XXXXXXXX)
rg --files --hidden --no-ignore "$object" -0 > "$receipt/files.nul"
[[ -s $receipt/files.nul ]]
while IFS= read -r -d '' item; do
 [[ -f $item && ! -L $item ]]
 if sudo -n fuser "$item"; then exit 1; else [[ $? == 1 ]]; fi
done < "$receipt/files.nul"
du -sb "$object" > "$receipt/original-size.txt"
tar --create --gzip --file "$archive" --directory "$parent" rocksdb.dir
tar --compare --gzip --file "$archive" --directory "$parent"
sha256sum "$archive" > "$receipt/archive.sha256"
mv -- "$object" "$backup/rocksdb.dir"
sha256sum --check "$receipt/archive.sha256"
printf 'root_archive=%s raw_backup=%s source_results_logs_untouched=1\n' "$archive" "$backup/rocksdb.dir" | tee "$receipt/result.txt"
df -B1 /home/ubuntu
