#!/usr/bin/env bash
# Native harness qualification only: NOT a 5B performance comparison.
set -Eeuo pipefail
[[ $# == 3 ]] || exit 2
result=$1
scratch=$2
unit=$3
[[ $result == /home/ubuntu/axiom-shared-cache-smoke.* && -d $result && ! -L $result ]]
[[ $scratch == /mnt/nvme1/axiom-shared-cache-smoke-db.* && -d $scratch && ! -L $scratch ]]
[[ $unit == axiom-ycsb-native-calibration-shared-cache-*.service ]]
[[ $(systemctl --user show "$unit" -p MainPID --value) == "$$" ]]
[[ -z $(find "$scratch" -mindepth 1 -maxdepth 1 -print -quit) ]]
cd "$result"
sha256sum -c input.sha256
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9
if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench'; then exit 2; fi
[[ ! -e run.log && ! -e tracked-service.status ]]
now() { date -u +%FT%TZ; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
printf 'state=RUNNING\nunit=%s\nservice_scope=user\nresult_dir=%s\nstarted_utc=%s\nservice_pid=%s\nservice_start_ticks=%s\nscratch=%s\n' \
    "$unit" "$result" "$(now)" "$$" "$(ticks "$$")" "$scratch" > tracked-service.status
finish() {
    rc=$?
    printf 'state=EXITED\nexit=%s\nfinished_utc=%s\n' "$rc" "$(now)" >> tracked-service.status
}
trap finish EXIT
for name in $(compgen -e); do
    case $name in AXIOM_*|MALLOC_ARENA_MAX|MALLOC_CONF|LD_PRELOAD) unset "$name" ;; esac
done
while IFS='=' read -r key value; do
    case $key in AXIOM_*|MALLOC_ARENA_MAX|TZ|LC_ALL) export "$key=$value" ;; *) exit 2 ;; esac
done < environment.txt
export AXIOM_ROLLING_OVERSIZED_FOLD=1
command=("$result/ycsb" -db axiom -threads 96 -P "$result/workload.properties"
    -p recordcount=10000000 -p operationcount=20000000
    -p loadthreadcount=16 -p runthreadcount=96 -p requestdistribution=zipfian
    -p readproportion=1 -p updateproportion=0 -p insertproportion=0
    -p scanproportion=0 -p readmodifywriteproportion=0 -p status.interval=5
    -p axiom.storage_backend=directory -p "axiom.dbpath=$scratch"
    -p axiom.disable_wal=true -p axiom.page_cache_bytes=65536
    -p axiom.page_cache_share_pipeline=true -p axiom.rolling_bottom=true
    -p axiom.memory_sample_ms=250 -p "axiom.memory_samples_path=$result/memory-samples.tsv"
    -s -load -run)
printf '%q ' "${command[@]}" > command.txt
printf '\n' >> command.txt
/usr/bin/time -v -o time.log "${command[@]}" > run.log 2>&1 &
wrapper=$!
printf 'wrapper_pid=%s\nwrapper_start_ticks=%s\n' "$wrapper" "$(ticks "$wrapper")" >> tracked-service.status
for ((attempt=0; attempt<100; attempt++)); do
    native=$(pgrep -P "$wrapper" -x ycsb || true)
    if [[ $native =~ ^[0-9]+$ ]]; then
        printf 'ycsb_pid=%s\nycsb_start_ticks=%s\n' "$native" "$(ticks "$native")" >> tracked-service.status
        break
    fi
    sleep 0.01
done
wait "$wrapper"
python3 verify_smoke.py "$result" > validation.json
printf 'validation=PASS\n' >> tracked-service.status
sha256sum run.log time.log memory-samples.tsv validation.json command.txt > results.sha256
