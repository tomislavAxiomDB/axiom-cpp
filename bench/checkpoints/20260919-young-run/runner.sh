#!/usr/bin/env bash
# Fresh candidate only; reuse archived controls. A run-local, checksummed
# identity binds the unit, binary, workload and exact terminal predecessor.
# An explicitly stopped predecessor requires its separately verified stop record;
# it is never treated as a completed benchmark or authority to stop a replacement.
set -Eeuo pipefail
export TZ=UTC LC_ALL=C
study=/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm
result=${BASH_SOURCE[0]%/*}
raw=/dev/nvme2n1
serial=AWS648C7147E0B6DA632
capacity=2199023255552
binary=$result/ycsb
status=$result/tracked-service.status
now() { date -u +%FT%TZ; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
fail() { printf 'young-run candidate refused: %s\n' "$*" >&2; exit 1; }
field() { awk -F= -v key="$2" '$1==key {v=substr($0,length(key)+2)} END {print v}' "$1"; }
identity() {
    [[ -b $raw && ! -L $raw && $(realpath -e "$raw") == "$raw" &&
       $(lsblk -dn -o SERIAL "$raw" | tr -d '[:space:]') == "$serial" &&
       $(lsblk -bdn -o SIZE "$raw" | tr -d '[:space:]') == 3750000000000 &&
       $(lsblk -nr -o NAME "$raw") == nvme2n1 ]] || fail device-identity
    local rc
    if findmnt -rn -S "$raw" > /dev/null; then fail device-mounted
    else rc=$?; [[ $rc == 1 ]] || fail mount-check; fi
}
idle() {
    local rc
    if pgrep -x 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench' > /dev/null; then fail competing-job
    else rc=$?; [[ $rc == 1 ]] || fail process-check; fi
    if sudo -n fuser "$raw" > /dev/null 2>&1; then fail device-open
    else rc=$?; [[ $rc == 1 ]] || fail device-open-check; fi
    [[ $(xargs < /sys/class/block/nvme2n1/inflight) == '0 0' ]] || fail device-io-inflight
    [[ -z $(find /sys/class/block/nvme2n1/holders -mindepth 1 -maxdepth 1 -print -quit) ]] || fail device-has-holders
}
restore() {
    identity
    idle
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
    restore
    exit 0
fi
[[ ${1:-} == --inside && $# == 1 && $EUID != 0 ]] || fail invocation
[[ ! -e run.log ]] || fail output-already-used
sha256sum -c input.sha256
source run-identity.env
[[ $unit == axiom-ycsb-postload-young-*-5b-*.service &&
   $(systemctl --user show "$unit" -p MainPID --value) == "$$" ]] || fail service-identity
rmw=0
case $workload in
    A) source_run=$study/runs/axiom-A.vr2ub1Qg; operations=1000000000
       distribution=zipfian; reads=0.5; updates=0.5; inserts=0; scans=0 ;;
    B) source_run=$study/runs/axiom-B.0pfz1DOH; operations=1000000000
       distribution=zipfian; reads=0.95; updates=0.05; inserts=0; scans=0 ;;
    C) source_run=$study/runs/axiom-C.5wY9UYcT; operations=500000000
       distribution=zipfian; reads=1; updates=0; inserts=0; scans=0 ;;
    D) source_run=$study/runs/axiom-D.383NMHts; operations=1000000000
       distribution=latest; reads=0.95; updates=0; inserts=0.05; scans=0 ;;
    E) source_run=$study/runs/axiom-E.kfoqWJqJ; operations=200000000
       distribution=zipfian; reads=0; updates=0; inserts=0.05; scans=0.95 ;;
    F) source_run=$study/runs/axiom-F.nRaQBQ8B; operations=1000000000
       distribution=zipfian; reads=0.5; updates=0; inserts=0; scans=0; rmw=0.5 ;;
    *) fail unsupported-workload ;;
esac
exec >> service.log 2>&1
sha256sum -c predecessor.sha256
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9 || fail benchmark-lock
identity
idle
[[ $(stat -c '%U:%G %a' "$raw") == 'root:disk 660' ]] || fail original-permissions
[[ $(df -B1 --output=avail "$result" | tail -1 | tr -d '[:space:]') -ge 2147483648 ]] || fail root-space
[[ $(sha256sum "$binary" | cut -d ' ' -f1) == "$expected_binary_sha256" ]] || fail binary-hash
(cd "$source_run" && sha256sum -c manifest.sha256 && sha256sum -c completed-results.sha256)
{
    printf 'state=RUNNING\nunit=%s\nresult_dir=%s\nstarted_utc=%s\n' "$unit" "$result" "$(now)"
    printf 'service_pid=%s\nservice_start_ticks=%s\nrunner_pid=%s\nrunner_start_ticks=%s\n' "$$" "$(ticks "$$")" "$$" "$(ticks "$$")"
    printf 'records=5000000000\noperations=%s\nthreads=96\nphases=load run\nworkload_letter=%s\n' "$operations" "$workload"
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
prior_status=$predecessor/tracked-service.status
[[ $(field "$prior_status" unit) == "$prior_unit" &&
   $(field "$prior_status" service_pid) == "$prior_service_pid" &&
   $(field "$prior_status" service_start_ticks) == "$prior_service_ticks" &&
   $(field "$prior_status" ycsb_pid) == "$prior_ycsb_pid" &&
   $(field "$prior_status" ycsb_start_ticks) == "$prior_ycsb_ticks" &&
   $(field "$prior_status" permission_restore) == PASS &&
   ! -e /proc/$prior_service_pid && ! -e /proc/$prior_ycsb_pid &&
   $(systemctl --user show "$prior_unit" -p ActiveState --value) == inactive &&
   $(systemctl --user show "$prior_unit" -p MainPID --value) == 0 ]] || fail predecessor-identity
case ${predecessor_terminal_kind:-completed} in
    completed)
        [[ $(field "$prior_status" state) == EXITED &&
           $(field "$prior_status" exit) == 0 &&
           $(field "$prior_status" validation) == PASS ]] || fail predecessor-incomplete ;;
    explicitly-stopped)
        # These exact request/verification files are also bound by the frozen
        # predecessor.sha256. Recheck live inactivity and raw-device ownership
        # above; historical verification alone does not authorize reuse.
        request=$predecessor/stop-request.env
        verification=$predecessor/stop-verification.env
        [[ -n ${prior_stop_request_utc:-} &&
           $(field "$prior_status" state) == FAILED &&
           $(field "$prior_status" exit) == 143 &&
           $(field "$request" stop_request_utc) == "$prior_stop_request_utc" &&
           $(field "$request" status_path) == "$prior_status" &&
           $(field "$request" unit) == "$prior_unit" &&
           $(field "$request" expected_main_pid) == "$prior_service_pid" &&
           $(field "$request" expected_main_start_ticks) == "$prior_service_ticks" &&
           $(field "$request" expected_ycsb_pid) == "$prior_ycsb_pid" &&
           $(field "$request" expected_ycsb_start_ticks) == "$prior_ycsb_ticks" &&
           $(field "$verification" stop_request_utc) == "$prior_stop_request_utc" &&
           $(field "$verification" unit) == "$prior_unit" &&
           $(field "$verification" original_main_pid) == "$prior_service_pid" &&
           $(field "$verification" original_ycsb_pid) == "$prior_ycsb_pid" &&
           $(field "$verification" original_processes_absent) == PASS &&
           $(field "$verification" guard_identity_validation) == PASS &&
           $(field "$verification" permission_restore) == PASS &&
           $(field "$verification" stop_authorization_exhausted) == 1 &&
           $(field "$prior_status" started_utc) < "$prior_stop_request_utc" ]] || fail stopped-predecessor-not-verified
        (cd "$predecessor" && sha256sum -c stopped-results.sha256) ;;
    *) fail unsupported-predecessor-terminal-kind ;;
esac
(cd "$study" && sha256sum -c provenance/binaries.sha256)
printf 'device=%s\nserial=%s\ncapacity_bytes=%s\ntrim_offset_bytes=0\ntrim_length_bytes=%s\nstarted_utc=%s\n' "$raw" "$serial" "$capacity" "$capacity" "$(now)" > preparation.env
sudo -n blkdiscard --offset 0 --length "$capacity" "$raw" > discard.log 2>&1
printf 'discard_completed_utc=%s\n' "$(now)" >> preparation.env
sudo -n "$study/bin/axiom-storage" format-raw "$raw" --confirm-destroy="$raw" --capacity-bytes="$capacity" > format.log 2>&1
printf 'format_completed_utc=%s\n' "$(now)" >> preparation.env
printf 'device=%s\nserial=%s\noriginal_owner=root:disk\noriginal_mode=0660\nchanged_utc=%s\n' "$raw" "$serial" "$(now)" > permission-change.env
sudo -n chown ubuntu:ubuntu "$raw"
sudo -n chmod 0600 "$raw"
header=$(od --endian=little -An -v -tu8 -w8 -N48 "$raw" | xargs)
frame=$(od --endian=little -An -v -tu8 -w8 -j4104 -N32 "$raw" | xargs)
root_record=$(od --endian=little -An -v -tu8 -w8 -j8192 -N56 "$raw" | xargs)
[[ $header == "3552301408156735553 2 $capacity 134217728 269484032 1048576" &&
   $frame == '1 0 57 1' && $root_record == '1 1 1 0 1 1 0' &&
   $(od --endian=little -An -tu8 -j12288 -N8 "$raw" | xargs) == 0 &&
   $(od --endian=little -An -tu8 -j134221824 -N8 "$raw" | xargs) == 0 ]] || fail fresh-pool-header
printf 'fresh_header=PASS\n' >> preparation.env
sleep 30
sleep 30
printf 'quiet_completed_utc=%s\n' "$(now)" >> preparation.env
idle
for name in $(compgen -e); do
    case $name in AXIOM_*|MALLOC_ARENA_MAX|MALLOC_CONF|LD_PRELOAD) unset "$name" ;; esac
done
while IFS='=' read -r key value; do
    case $key in AXIOM_*|MALLOC_ARENA_MAX|TZ|LC_ALL) export "$key=$value" ;; *) fail unexpected-environment-key ;; esac
done < "$source_run/environment.txt"
command=("$binary" -db axiom -threads 96 -P "$source_run/workload.properties"
    -p loadthreadcount=16 -p runthreadcount=96 -p recordcount=5000000000 -p "operationcount=$operations"
    -p "requestdistribution=$distribution" -p status.interval=10 -p measurementtype=hdrhistogram
    -p "readproportion=$reads" -p "updateproportion=$updates" -p "insertproportion=$inserts"
    -p "scanproportion=$scans" -p "readmodifywriteproportion=$rmw"
    -p minscanlength=1 -p maxscanlength=100 -p scanlengthdistribution=uniform
    -p axiom.storage_backend=raw -p "axiom.storage_path=$raw"
    -p "axiom.dbpath=$result/logical-db" -p axiom.page_cache_bytes=65536
    -p axiom.routing_sample_ms=250 -p "axiom.routing_samples_path=$result/routing-samples.tsv"
    -p axiom.memory_sample_ms=250 -p "axiom.memory_samples_path=$result/memory-samples.tsv"
    -s -load -run)
printf '%q ' "${command[@]}" > command.txt
printf '\n' >> command.txt
(env | rg '^(AXIOM_|MALLOC_ARENA_MAX=|TZ=|LC_ALL=)' || true) | sort > environment.txt
sha256sum runner.sh run-identity.env decision-record.md "$binary" "$source_run/workload.properties" command.txt environment.txt > manifest.sha256
S_TIME_FORMAT=ISO iostat -y -t -x -c -d -m nvme2n1 1 > iostat.log 2>&1 & iostat_pid=$!
/usr/bin/time -v -o time.log "${command[@]}" > run.log 2>&1 & wrapper_pid=$!
ycsb_pid=
for ((n=0;n<100;n++)); do
    for child in $(pgrep -P "$wrapper_pid" || true); do
        if [[ /proc/$child/exe -ef $binary ]]; then ycsb_pid=$child; break; fi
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
if [[ $exit_code == 0 ]] && python3 "$result/validate.py" axiom "$workload" "$operations" run.log --telemetry > summary.json 2> validation.log; then
    validation=PASS
else
    [[ $exit_code != 0 ]] || exit_code=1
fi
printf 'validation=%s\n' "$validation" >> "$status"
{
    printf 'state=EXITED\nexit=%s\nfinished_utc=%s\n' "$exit_code" "$(now)"
    awk '/^(Load|Run) (runtime\(sec\)|throughput\(ops\/sec\)|operations\(ops\)|cleanup\(sec\)):/ {print}' run.log
} >> "$status"
sha256sum run.log time.log command.txt environment.txt preparation.env summary.json > completed-results.sha256
terminal=true
exit "$exit_code"
