#!/usr/bin/env bash
# E-regression bisect point: fresh raw 2 TiB pool, RECORDS records loaded with the
# September 5B parameters (properties, AXIOM_* env, 16 load / 96 run clients, 64 KiB
# cache), then YCSB E (95% scan 1-100 uniform, 5% insert, zipfian) for OPS operations.
#   --launch NAME YCSB_BINARY RECORDS OPS    starts a tracked systemd --user unit
# Campaign-owned; no engine or harness changes.
set -Eeuo pipefail
export TZ=UTC LC_ALL=C
study=/mnt/nvme1/axiom-pressure-service.20261020/kv
raw=/dev/nvme2n1
raw_serial=AWS648C7147E0B6DA632
capacity=2199023255552
now() { date -u +%FT%TZ; }
fail() { printf 'bisect point refused: %s\n' "$*" >&2; exit 1; }
check_idle() {
    if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|splinterdb_test' > /dev/null; then fail competing-benchmark; fi
}
check_raw() {
    [[ -b $raw && ! -L $raw && $(lsblk -dn -o SERIAL "$raw" | tr -d '[:space:]') == "$raw_serial" &&
       $(lsblk -bdn -o SIZE "$raw" | tr -d '[:space:]') == 3750000000000 ]] || fail raw-device-identity
    [[ -z $(find /sys/class/block/nvme2n1/holders -mindepth 1 -maxdepth 1 -print -quit) ]] || fail raw-has-holders
    if findmnt -rn -S "$raw" > /dev/null; then fail raw-is-mounted; fi
    if sudo -n fuser "$raw" > /dev/null 2>&1; then fail raw-is-open; fi
    [[ $(xargs < /sys/class/block/nvme2n1/inflight) == '0 0' ]] || fail raw-io-inflight
}
restore_raw() {
    if [[ -b $raw && $(lsblk -dn -o SERIAL "$raw" | tr -d '[:space:]') == "$raw_serial" ]] &&
       sudo -n chown root:disk "$raw" && sudo -n chmod 0660 "$raw" &&
       [[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]]; then
        printf 'permission_restore=PASS\n' >> "$status"
    else printf 'permission_restore=FAILED\n' >> "$status"; fi
}

if [[ ${1:-} == --launch ]]; then
    [[ $# == 5 ]] || fail 'usage: --launch NAME YCSB_BINARY RECORDS OPS'
    name=$2; binary=$3; records=$4; ops=$5
    [[ $name =~ ^[a-z0-9-]+$ && -x $binary && $records =~ ^[1-9][0-9]*$ && $ops =~ ^[1-9][0-9]*$ ]] || fail args
    check_idle
    result=$(mktemp -d "$study/runs/$name.XXXXXX")
    unit=axiom-ycsb-range-e-$name-${result##*.}.service
    cp -- "$binary" "$result/ycsb"; cp -- "${BASH_SOURCE[0]}" "$result/runner.sh"
    sha256sum "$result/ycsb" > "$result/ycsb.sha256"
    printf 'name=%s\nsource_binary=%s\nrecords=%s\noperations=%s\nunit=%s\nresult_dir=%s\nsched_mode=%s\nflush_exempt=%s\n' \
        "$name" "$binary" "$records" "$ops" "$unit" "$result" "${SCHED_MODE:-off}" "${FLUSH_EXEMPT:-0}" > "$result/launch.env"
    printf 'state=SUBMITTING\nunit=%s\n' "$unit" > "$result/tracked-service.status"
    systemd-run --user --quiet --collect --unit="$unit" --property=Type=exec \
        --property=KillMode=control-group --property=TimeoutStopSec=30s --property=LimitNOFILE=1048576 \
        --property="ExecStopPost=/usr/bin/bash $result/runner.sh --restore $result" \
        /usr/bin/bash "$result/runner.sh" --inside "$result"
    printf 'unit=%s\nresult_dir=%s\n' "$unit" "$result"
    exit 0
fi

if [[ ${1:-} == --restore ]]; then
    result=$2; status=$result/tracked-service.status
    [[ ${result%/*} == "$study/runs" ]] || fail restore-target
    exec 9>/mnt/nvme1/.axiom-benchmark.lock
    for ((n=0; n<30; n++)); do flock -n 9 && break; sleep 1; done
    check_idle
    [[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]] || restore_raw
    exit 0
fi

[[ ${1:-} == --inside && $# == 2 ]] || fail invocation
result=$2; cd "$result"; status=$result/tracked-service.status
exec >> service.log 2>&1
name=$(awk -F= '$1=="name"{print $2}' launch.env); records=$(awk -F= '$1=="records"{print $2}' launch.env)
ops=$(awk -F= '$1=="operations"{print $2}' launch.env)
printf 'state=RUNNING\nunit=%s\nstarted_utc=%s\nservice_pid=%s\n' "$(awk -F= '$1=="unit"{print $2}' launch.env)" "$(now)" "$$" > "$status"
terminal=false; formatted=false
on_exit() {
    local rc=$?
    [[ $formatted != true ]] || restore_raw
    [[ $terminal == true ]] || printf 'state=FAILED\nexit=%s\nfinished_utc=%s\n' "$rc" "$(now)" >> "$status"
    trap - EXIT; exit "$rc"
}
trap on_exit EXIT; trap 'exit 143' TERM
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9 || fail benchmark-lock-busy
check_idle; check_raw
[[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]] || fail unexpected-original-permissions
python3 -B /mnt/nvme1/axiom-pressure-service.20261020/kv_candidate_guard_waloff_e_v17.py candidate "$result" > config-guard.log 2>&1
sudo -n python3 -B /mnt/nvme1/axiom-pressure-service.20261020/kv_candidate_guard_waloff_e_v17.py backup > backup-guard.log 2>&1
sudo -n blkdiscard --offset 0 --length "$capacity" "$raw" > discard.log 2>&1
sudo -n "$study/bin/axiom-storage" format-raw "$raw" --confirm-destroy="$raw" --capacity-bytes="$capacity" > format.log 2>&1
formatted=true
sudo -n chown ubuntu:ubuntu "$raw"; sudo -n chmod 0600 "$raw"
header=$(od --endian=little -An -v -tu8 -w8 -N48 "$raw" | xargs)
[[ $header == "3552301408156735553 2 $capacity 134217728 269484032 1048576" ]] || fail not-fresh-formatted-pool
sleep 30
check_idle
for v in $(compgen -e); do case $v in AXIOM_*|MALLOC_ARENA_MAX|MALLOC_CONF|LD_PRELOAD) unset "$v" ;; esac; done
export MALLOC_ARENA_MAX=16 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_PACE_COMPENSATE=1
sched_mode=$(awk -F= '$1=="sched_mode"{print $2}' launch.env); sched_mode=${sched_mode:-off}
flush_exempt=$(awk -F= '$1=="flush_exempt"{print $2}' launch.env)
export AXIOM_WAL_FSYNC_MS=5 AXIOM_TRLMAP_PARALLEL_REMOVE=1 AXIOM_IO_SCHED_MODE=$sched_mode
export AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1
export AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1
export AXIOM_ROUTE_STREAMING=1 AXIOM_PHASE_TRACE=1 AXIOM_FUSE_UPPER_COHORTS=0
export AXIOM_EXACT_COHORT_CARRY=1 AXIOM_SCAN_MERGE_ADMISSION=1 AXIOM_PRETERMINAL_FOLD=1
[[ $flush_exempt != 1 ]] || export AXIOM_IO_PRESSURE_FLUSH_EXEMPT=1
command=("$result/ycsb" -db axiom -threads 96 -P "$study/storage_pool_ycsb.properties"
    -p loadthreadcount=16 -p runthreadcount=96 -p "recordcount=$records" -p "operationcount=$ops"
    -p requestdistribution=zipfian -p status.interval=10 -p measurementtype=hdrhistogram
    -p readproportion=0 -p updateproportion=0 -p insertproportion=0.05 -p scanproportion=0.95
    -p readmodifywriteproportion=0 -p minscanlength=1 -p maxscanlength=100 -p scanlengthdistribution=uniform
    -p axiom.storage_backend=raw -p "axiom.storage_path=$raw" -p "axiom.dbpath=$result/logical-db"
    -p axiom.page_cache_bytes=65536 -p axiom.page_cache_share_pipeline=true -p axiom.disable_wal=true -s -load -run)
printf '%q ' "${command[@]}" > command.txt; echo >> command.txt
env | grep -E '^(AXIOM_|MALLOC_ARENA_MAX=)' | sort > environment.txt
python3 -B /mnt/nvme1/axiom-pressure-service.20261020/kv_candidate_guard_waloff_e_v17.py invocation "$result" > invocation-guard.log 2>&1
S_TIME_FORMAT=ISO iostat -y -t -x -d -m nvme2n1 1 > iostat.log 2>&1 & iostat_pid=$!
set +e
/usr/bin/time -v -o time.log "${command[@]}" > run.log 2>&1; rc=$?
set -e
kill "$iostat_pid" 2>/dev/null || true; wait "$iostat_pid" 2>/dev/null || true
errors=$(grep -cE 'FATAL:|terminate called|Assertion .*failed|Segmentation fault' run.log || true)
{
    printf 'state=EXITED\nexit=%s\nfatal_lines=%s\nfinished_utc=%s\n' "$rc" "$errors" "$(now)"
    grep -E '^(Load|Run) (runtime\(sec\)|throughput\(ops/sec\)):' run.log | sed 's/: /=/' | tr ' ' '_'
    grep -E '^\[axiom-ycsb-read-failures\]|^\[axiom-scan\] phase=foreground ' run.log | head -3
} >> "$status"
terminal=true
exit "$rc"
