#!/usr/bin/env bash
# One frozen, fresh Splinter arm. Only validated disposable raw scratch is replaced.
set -Eeuo pipefail
export TZ=UTC LC_ALL=C
result=${BASH_SOURCE[0]%/*}
raw=/dev/nvme2n1
serial=AWS648C7147E0B6DA632
capacity=1211180777472
status=$result/tracked-service.status
now() { date -u +%FT%TZ; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
field() { awk -F= -v key="$2" '$1==key {v=substr($0,length(key)+2)} END {print v}' "$1"; }
fail() { printf 'Splinter arm refused: %s\n' "$*" >&2; exit 1; }
identity() {
    [[ -b $raw && ! -L $raw && $(realpath -e "$raw") == "$raw" &&
       $(lsblk -dn -o SERIAL "$raw" | tr -d '[:space:]') == "$serial" &&
       $(lsblk -bdn -o SIZE "$raw" | tr -d '[:space:]') == 3750000000000 &&
       $(lsblk -nr -o NAME "$raw") == nvme2n1 ]] || fail device-identity
    local rc
    if findmnt -rn -S "$raw" >/dev/null; then fail device-mounted
    else rc=$?; [[ $rc == 1 ]] || fail mount-check; fi
}
idle() {
    local rc
    if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|splinterdb_test' >/dev/null; then fail competing-job
    else rc=$?; [[ $rc == 1 ]] || fail process-check; fi
    if sudo -n fuser "$raw" >/dev/null 2>&1; then fail device-open
    else rc=$?; [[ $rc == 1 ]] || fail device-open-check; fi
    [[ $(xargs < /sys/class/block/nvme2n1/inflight) == '0 0' ]] || fail inflight-io
    [[ -z $(find /sys/class/block/nvme2n1/holders -mindepth 1 -maxdepth 1 -print -quit) ]] || fail device-holders
}
restore() {
    identity; idle
    sudo -n chown root:disk "$raw"
    sudo -n chmod 0660 "$raw"
    [[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]] || fail permissions
    printf 'permission_restore=PASS\npermission_restore_utc=%s\n' "$(now)" >> "$status"
}
cd "$result"
if [[ ${1:-} == --restore-after-stop ]]; then
    [[ -f permission-change.env ]] || exit 0
    exec 9>/mnt/nvme1/.axiom-benchmark.lock
    flock -w 10 9 || fail benchmark-lock
    # Group termination can briefly leave this child visible to pgrep.
    stopped_child=$(field "$status" ycsb_pid)
    if [[ $stopped_child =~ ^[0-9]+$ ]]; then
        for ((n=0;n<100;n++)); do
            [[ -e /proc/$stopped_child ]] || break
            sleep .05
        done
        [[ ! -e /proc/$stopped_child ]] || fail stopped-child-still-present
    fi
    restore
    exit 0
fi
[[ ${1:-} == --inside && $# == 1 && $EUID != 0 ]] || fail invocation
[[ ! -e run.log && ! -e "$status" ]] || fail already-used
sha256sum -c input.sha256
source run-identity.env
[[ $unit == axiom-ycsb-postload-splinter-96-tight-*-5b-20260920-*.service &&
   $(systemctl --user show "$unit" -p MainPID --value) == "$$" ]] || fail service-identity
exec >> service.log 2>&1
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9 || fail benchmark-lock
identity; idle
[[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]] || fail original-permissions
[[ $(df -B1 --output=avail "$result" | tail -1 | tr -d '[:space:]') -ge 1073741824 ]] || fail root-space
sha256sum -c predecessor.sha256
prior_status=$predecessor/tracked-service.status
[[ $(field "$prior_status" unit) == "$prior_unit" &&
   $(field "$prior_status" service_pid) == "$prior_service_pid" &&
   $(field "$prior_status" service_start_ticks) == "$prior_service_ticks" &&
   $(field "$prior_status" ycsb_pid) == "$prior_ycsb_pid" &&
   $(field "$prior_status" ycsb_start_ticks) == "$prior_ycsb_ticks" &&
   $(field "$prior_status" wrapper_pid) == "$prior_wrapper_pid" &&
   $(field "$prior_status" permission_restore) == PASS &&
   ! -e /proc/$prior_service_pid && ! -e /proc/$prior_ycsb_pid && ! -e /proc/$prior_wrapper_pid &&
   $(systemctl --user show "$prior_unit" -p ActiveState --value) == inactive &&
   $(systemctl --user show "$prior_unit" -p MainPID --value) == 0 ]] || fail predecessor
[[ $prior_outcome == user_cancelled && $workload == A &&
   $predecessor == /home/ubuntu/axiom-splinter-tight-5b.20260920.TQYD0qNS/runs/B &&
   $campaign_root == "${result%/runs/A}" &&
   $(field "$prior_status" state) == FAILED && $(field "$prior_status" exit) == 143 ]] || fail cancellation-scope
python3 "$campaign_root/controller.py" --verify-initial-predecessor
[[ $(sha256sum ycsb | cut -d ' ' -f1) == "$expected_binary_sha256" &&
   $(sha256sum libsplinterdb.so | cut -d ' ' -f1) == "$expected_library_sha256" ]] || fail engine-hashes
[[ $discard_bytes == "$capacity" ]] || fail discard-scope
rmw=0; run_threads=96; normal_bg=16
case $workload in
    A) operations=1000000000; distribution=zipfian; reads=0.5; updates=0.5; inserts=0; scans=0 ;;
    B) operations=1000000000; distribution=zipfian; reads=0.95; updates=0.05; inserts=0; scans=0 ;;
    C) operations=500000000; distribution=zipfian; reads=1; updates=0; inserts=0; scans=0; normal_bg=4 ;;
    D) operations=1000000000; distribution=latest; reads=0.95; updates=0; inserts=0.05; scans=0 ;;
    E) operations=200000000; distribution=zipfian; reads=0; updates=0; inserts=0.05; scans=0.95 ;;
    F) operations=1000000000; distribution=zipfian; reads=0.5; updates=0; inserts=0; scans=0; rmw=0.5 ;;
    *) fail workload ;;
esac
{
    printf 'state=RUNNING\nunit=%s\nresult_dir=%s\nstarted_utc=%s\n' "$unit" "$result" "$(now)"
    printf 'service_pid=%s\nservice_start_ticks=%s\n' "$$" "$(ticks "$$")"
    printf 'records=5000000000\noperations=%s\nthreads=%s\nphases=load run\nworkload_letter=%s\n' "$operations" "$run_threads" "$workload"
    printf 'cache_bytes=6442450944\ncache_kind=unified\narena_bytes=%s\n' "$capacity"
} > "$status"
terminal=false
on_exit() {
    local rc=$?
    if [[ $terminal != true ]]; then
        [[ $rc != 0 ]] || rc=1
        printf 'state=FAILED\nexit=%s\nfinished_utc=%s\n' "$rc" "$(now)" >> "$status"
    fi
    trap - EXIT
    exit "$rc"
}
trap on_exit EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
printf 'device=%s\nserial=%s\ncapacity_bytes=%s\ntrim_offset_bytes=0\ntrim_length_bytes=%s\nstarted_utc=%s\n' "$raw" "$serial" "$capacity" "$discard_bytes" "$(now)" > preparation.env
sudo -n blkdiscard --offset 0 --length "$discard_bytes" "$raw" > discard.log 2>&1
printf 'discard_completed_utc=%s\nprewrite_bytes=0\n' "$(now)" >> preparation.env
printf 'device=%s\nserial=%s\noriginal_owner=root:disk\noriginal_mode=0660\nchanged_utc=%s\n' "$raw" "$serial" "$(now)" > permission-change.env
sudo -n chown ubuntu:ubuntu "$raw"
sudo -n chmod 0600 "$raw"
sleep 30
sleep 30
identity; idle
printf 'quiet_completed_utc=%s\n' "$(now)" >> preparation.env
for name in $(compgen -e); do
    case $name in AXIOM_*|MALLOC_ARENA_MAX|MALLOC_CONF|LD_PRELOAD|LD_LIBRARY_PATH) unset "$name" ;; esac
done
export LD_LIBRARY_PATH=$result
ulimit -c 0
command=("$result/ycsb" -db splinterdb -threads "$run_threads" -P "$result/workload.properties"
    -p loadthreadcount=20 -p "runthreadcount=$run_threads" -p recordcount=5000000000 -p "operationcount=$operations"
    -p "requestdistribution=$distribution" -p status.interval=10 -p measurementtype=hdrhistogram
    -p "readproportion=$reads" -p "updateproportion=$updates" -p "insertproportion=$inserts"
    -p "scanproportion=$scans" -p "readmodifywriteproportion=$rmw"
    -p minscanlength=1 -p maxscanlength=100 -p scanlengthdistribution=uniform
    -p "splinterdb.dbpath=$raw" -p splinterdb.direct=true -p splinterdb.use_log=true
    -p splinterdb.cache_mb=6144 -p splinterdb.disk_gb=1128 -p splinterdb.memtable_mb=192
    -p splinterdb.checkpoint_mb=4352 -p splinterdb.page_kb=4 -p splinterdb.extent_kb=128
    -p splinterdb.fanout=8 -p splinterdb.io_qd=256 -p splinterdb.filter_hash_bits=26
    -p splinterdb.load_normal_bg=32 -p "splinterdb.run_normal_bg=$normal_bg"
    -p splinterdb.load_memtable_bg=2 -p splinterdb.run_memtable_bg=2
    -p splinterdb.scan_prefetch=false -p splinterdb.open_existing=false -s -load -run)
printf '%q ' "${command[@]}" > command.txt
printf '\n' >> command.txt
(env | rg '^(AXIOM_|MALLOC_|LD_|TZ=|LC_ALL=)' || true) | sort > environment.txt
sha256sum runner.sh run-identity.env ycsb libsplinterdb.so workload.properties command.txt environment.txt > manifest.sha256
S_TIME_FORMAT=ISO iostat -y -t -x -c -d -m nvme2n1 1 > iostat.log 2>&1 & iostat_pid=$!
/usr/bin/time -v -o time.log "${command[@]}" > run.log 2>&1 & wrapper_pid=$!
ycsb_pid=
for ((n=0;n<100;n++)); do
    for child in $(pgrep -P "$wrapper_pid" || true); do
        if [[ /proc/$child/exe -ef $result/ycsb ]]; then ycsb_pid=$child; break; fi
    done
    [[ -z $ycsb_pid ]] || break
    kill -0 "$wrapper_pid" 2>/dev/null || break
    sleep .05
done
[[ -n $ycsb_pid ]] || fail missing-ycsb-pid
ycsb_ticks=$(ticks "$ycsb_pid")
printf 'ycsb_pid=%s\nycsb_start_ticks=%s\nwrapper_pid=%s\n' "$ycsb_pid" "$ycsb_ticks" "$wrapper_pid" >> "$status"
printf 'cpu_io_begin_us=%s\n' "${EPOCHREALTIME/./}" >> "$status"
bash "$result/sample_process_system_io.sh" "$ycsb_pid" "$ycsb_ticks" nvme2n1 "$result/cpu-io-samples.tsv" 250 > cpu-io-sampler.log 2>&1 & sampler_pid=$!
set +e
wait "$wrapper_pid"; exit_code=$?
set -e
printf 'cpu_io_end_us=%s\n' "${EPOCHREALTIME/./}" >> "$status"
for monitor in "$iostat_pid" "$sampler_pid"; do
    kill "$monitor" 2>/dev/null || true
    wait "$monitor" 2>/dev/null || true
done
restore
validation=FAIL
if [[ $exit_code == 0 ]] && python3 "$result/validate.py" "$workload" run.log --telemetry > summary.json 2> validation.log; then
    validation=PASS
else
    [[ $exit_code != 0 ]] || exit_code=1
fi
printf 'validation=%s\nstate=EXITED\nexit=%s\nfinished_utc=%s\n' "$validation" "$exit_code" "$(now)" >> "$status"
sha256sum run.log time.log command.txt environment.txt preparation.env summary.json validation.log cpu-io-samples.tsv iostat.log > completed-results.sha256
terminal=true
exit "$exit_code"
