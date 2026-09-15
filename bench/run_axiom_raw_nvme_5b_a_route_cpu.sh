#!/usr/bin/env bash
# One candidate only: preformatted bare NVMe, 5B load + 1B YCSB A.
# NEVER formats, discards, prewrites, unmounts, deletes stores, or grants device
# access. Preparation is separate. Optional receipt-authorized cleanup restores
# the recorded root:disk 0660 permissions after this run.
# Use the existing stop_tracked_ycsb_run.sh for a timestamp-bound stop request.
# Candidate default is 64 KiB; optional fourth launch argument: cache bytes (4..512 KiB powers
# of two, 1 MiB or 8 MiB). Below 256 KiB requires the small-cache implementation.
set -Eeuo pipefail
export TZ=UTC LC_ALL=C
device=/dev/nvme2n1
serial=AWS648C7147E0B6DA632
capacity=2199023255552
now() { date -u +%FT%TZ; }
field() { awk -v key="$2" 'index($0,key"=")==1 {v=substr($0,length(key)+2)} END {print v}' "$1"; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
fail() { printf 'raw candidate refused: %s\n' "$*" >&2; exit 1; }
validate() {
    case ${2:-0} in 0|4096|8192|16384|32768|65536|131072|262144|524288|1048576|8388608) ;; *) return 2 ;; esac
    awk -v cache_bytes="${2:-0}" '
      function v(key, i) {for(i=1;i<=NF;i++) if(index($i,key"=")==1) return substr($i,length(key)+2); return ""}
      function positive(x) {return x ~ /^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ && x+0>0 && x+0<1e300}
      /^Load threads:/ {lt++; if($3!=16) bad=1}
      /^Run threads:/ {rt++; if($3!=96) bad=1}
      /^Load operations\(ops\):/ {lc++; if($3!=5000000000) bad=1}
      /^Run operations\(ops\):/ {rc++; if($3!=1000000000) bad=1}
      /^Load runtime\(sec\):/ {lr++; if(!positive($3)) bad=1}
      /^Run runtime\(sec\):/ {rr++; if(!positive($3)) bad=1}
      /^Load throughput\(ops\/sec\):/ {lp++; if(!positive($3)) bad=1}
      /^Run throughput\(ops\/sec\):/ {rp++; if(!positive($3)) bad=1}
      /^Run cleanup\(sec\):/ {cl++; if($3!~/^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || $3+0<0 || $3+0>=1e300) bad=1}
      /^AXIOM_CONFIG / {cfg++; if(v("storage_backend")!="raw" || v("storage_path")!="/dev/nvme2n1" || v("memtable_pipeline_budget_bytes")!="637534208" || v("trl_governor_fpr")!="0.05" || v("wal")!="enabled") bad=1}
      /^\[config\] page_cache_bytes=/ {pc++; if(v("page_cache_bytes")!=cache_bytes || v("slots")!=cache_bytes/4096 || v("enabled")!="1") bad=1}
      # Frozen adapter prints budget_bytes >> 20: sub-MiB caches report budget_mb=0.
      # Exact constructor bytes and both slot counts distinguish it from OFF.
      /^\[axiom-cache\] phase=foreground / {cache++; if(v("budget_mb")!~/^[0-9]+$/ || v("budget_mb")!=int(cache_bytes/1048576) || v("slots")!=cache_bytes/4096 || v("resident")+0>cache_bytes/4096 || (cache_bytes>0 && v("hits")+0<=0)) bad=1}
      /^\[axiom-ycsb-read-failures\]/ {reads++; if(v("not_found")!="0" || v("get_error")!="0" || v("decode_error")!="0") bad=1}
      /^\[axiom-wal-sync\]/ {wal++; if(v("errors")!="0") bad=1}
      /^\[axiom-storage\] phase=settled / {pool++; if(v("capacity_bytes")!="2199023255552") bad=1}
      /^\[axiom-wal-write-pipeline\]/ {pipe++; if(v("errors")!="0" || v("submitted_blocks")+0<=0 || v("submitted_blocks")!=v("completed_blocks") || v("peak_active_writers")+0<2 || v("peak_active_writers")+0>4 || v("peak_buffer_bytes")!="327680" || v("live_buffer_bytes")+0>327680) bad=1}
      /FATAL:|terminate called|Assertion .*failed/ {bad=1}
      /\[(INSERT|READ|UPDATE|SCAN|READMODIFYWRITE|DELETE)[_-]FAILED: Count=[1-9]/ {bad=1}
      {if(match($0,/\[READ: Count=[0-9]+/)) {n=substr($0,RSTART,RLENGTH); sub(/^.*Count=/,"",n); readcalls=n}
       if(match($0,/\[UPDATE: Count=[0-9]+/)) {n=substr($0,RSTART,RLENGTH); sub(/^.*Count=/,"",n); updatecalls=n}
       if(match($0,/\[INSERT: Count=[0-9]+/)) {n=substr($0,RSTART,RLENGTH); sub(/^.*Count=/,"",n); inserts=n}}
      END {exit !(lt==1 && rt==1 && lc==1 && rc==1 && lr==1 && rr==1 && lp==1 && rp==1 && cl==1 && cfg==1 && cache==1 && pc==(cache_bytes>0?1:0) && reads>0 && wal>0 && pool>0 && pipe==1 && readcalls>490000000 && readcalls<510000000 && updatecalls>490000000 && updatecalls<510000000 && readcalls+updatecalls==1000000000 && inserts==5000000000 && !bad)}
    ' "$1"
}
if [[ ${1:-} == --validate ]]; then [[ $# == 2 || $# == 3 ]] || exit 2; validate "$2" "${3:-0}"; exit; fi
if [[ ${1:-} == --self-test ]]; then
    fixture=$'Load threads: 16\nRun threads: 96\nLoad operations(ops): 5000000000\nRun operations(ops): 1000000000\nLoad runtime(sec): 700\nRun runtime(sec): 1000\nLoad throughput(ops/sec): 3000000\nRun throughput(ops/sec): 500000\nRun cleanup(sec): 0.1\nAXIOM_CONFIG storage_backend=raw storage_path=/dev/nvme2n1 memtable_pipeline_budget_bytes=637534208 trl_governor_fpr=0.05 wal=enabled\n[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0\n[axiom-wal-sync] errors=0\n[axiom-storage] phase=settled capacity_bytes=2199023255552\n5000000000 operations; [INSERT: Count=5000000000 Avg=1]\n1000000000 operations; [READ: Count=500000000 Avg=1] [UPDATE: Count=500000000 Avg=1]'
    fixture+=$'\n[axiom-wal-write-pipeline] submitted_blocks=100 completed_blocks=100 peak_active_writers=4 live_buffer_bytes=327680 peak_buffer_bytes=327680 errors=0'
    fixture+=$'\n[axiom-cache] phase=foreground budget_mb=0 slots=0 resident=0 hits=0 misses=0'
    validate /dev/stdin <<< "$fixture"
    for mutation in 'completed_blocks=99' 'peak_active_writers=1' 'peak_active_writers=5' 'peak_buffer_bytes=655360'; do
        key=${mutation%%=*}
        case $key in
          completed_blocks) old=completed_blocks=100 ;;
          peak_active_writers) old=peak_active_writers=4 ;;
          peak_buffer_bytes) old=peak_buffer_bytes=327680 ;;
        esac
        if validate /dev/stdin <<< "${fixture/$old/$mutation}"; then fail "validator accepted $mutation"; fi
    done
    for item in 'Count=500000000' 'Count=5000000000' 'Run threads: 96' 'Load threads: 16' 'storage_backend=raw' 'trl_governor_fpr=0.05' 'capacity_bytes=2199023255552'; do
        if validate /dev/stdin <<< "${fixture/$item/INVALID}"; then fail "validator accepted missing $item"; fi
    done
    for item in not_found get_error decode_error errors; do
        if validate /dev/stdin <<< "${fixture/$item=0/$item=1}"; then fail "validator accepted $item"; fi
    done
    for operation in READ INSERT UPDATE SCAN; do
        for separator in _ -; do
            if validate /dev/stdin <<< "$fixture"$'\n['"$operation${separator}FAILED: Count=1 Avg=0]"; then fail accepted-failed-operation; fi
        done
    done
    for bytes in 4096 8192 16384 32768 65536 131072 262144 524288 1048576 8388608; do
        slots=$((bytes/4096)); mb=$((bytes/1048576))
        cached=${fixture/'budget_mb=0 slots=0 resident=0 hits=0 misses=0'/"budget_mb=$mb slots=$slots resident=$slots hits=100 misses=100"}
        cached+=$'\n'"[config] page_cache_bytes=$bytes slots=$slots enabled=1"
        validate /dev/stdin "$bytes" <<< "$cached"
        for wrong in 0 4096 8192 16384 32768 65536 131072 262144 524288 1048576 8388608; do
            if [[ $wrong != "$bytes" ]] && validate /dev/stdin "$wrong" <<< "$cached"; then fail "accepted $bytes as $wrong"; fi
        done
        if validate /dev/stdin "$bytes" <<< "$fixture"; then fail accepted-off-as-cache; fi
        for item in "page_cache_bytes=$bytes" "budget_mb=$mb" "slots=$slots" 'hits=100'; do
            if validate /dev/stdin "$bytes" <<< "${cached/$item/INVALID}"; then fail "accepted invalid cache $item"; fi
        done
        if validate /dev/stdin "$bytes" <<< "${cached//slots=$slots/slots=0}"; then fail accepted-wrong-slots; fi
        if [[ $bytes -lt 1048576 ]] && validate /dev/stdin "$bytes" <<< "${cached/budget_mb=0/budget_mb=0.5}"; then fail accepted-nonexistent-fractional-footer; fi
    done
    if validate /dev/stdin 2097152 <<< "$fixture"; then fail accepted-unsupported-budget; fi
    printf 'PASS: exact 5B load/1B A counts, clients, backend/capacity, FPR, 0/4..512KiB/1MiB/8MiB caches, and failure validators\n'
    exit 0
fi
check_receipt() {
    local receipt=$1
    [[ -f $receipt && ! -L $receipt ]] || fail missing-preparation-receipt
    [[ $(field "$receipt" device) == "$device" && $(field "$receipt" serial) == "$serial" &&
       $(field "$receipt" pool_capacity_bytes) == "$capacity" &&
       $(field "$receipt" fresh_format) == yes &&
       $(field "$receipt" format_completed_utc) =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] || fail receipt-identity-or-format
    case $(field "$receipt" trim_policy) in
      none) ;;
      bounded-discard)
        [[ $(field "$receipt" trim_offset_bytes) == 0 && $(field "$receipt" trim_length_bytes) == "$capacity" &&
           $(field "$receipt" trim_completed_utc) =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] || fail invalid-trim-receipt ;;
      *) fail missing-explicit-trim-policy ;;
    esac
}
check_device() {
    local rc nodes holders
    [[ -b $device && ! -L $device && $(realpath -e "$device") == "$device" ]] || fail wrong-device-type
    [[ $(lsblk -dn -o SERIAL "$device" | tr -d '[:space:]') == "$serial" ]] || fail wrong-device-serial
    nodes=$(lsblk -nr -o NAME "$device")
    [[ $nodes == nvme2n1 ]] || fail device-has-partitions-or-dependent-devices
    holders=$(find /sys/class/block/nvme2n1/holders -mindepth 1 -maxdepth 1 -print -quit)
    [[ -z $holders ]] || fail device-has-holders
    if findmnt -rn -S "$device" >/dev/null; then fail device-is-mounted
    else rc=$?; [[ $rc == 1 ]] || fail mount-check-failed; fi
    if sudo -n fuser "$device" > /dev/null 2>&1; then fail device-has-open-users
    else rc=$?; [[ $rc == 1 ]] || fail open-user-check-failed; fi
    if pgrep -x 'ycsb|axiom-cpp|fio|db_bench|splinterdb_test' >/dev/null; then fail competing-benchmark
    else rc=$?; [[ $rc == 1 ]] || fail process-check-failed; fi
    [[ $(findmnt --mountpoint /mnt/nvme1 -nr -o SOURCE) == /dev/nvme1n1 ]] || fail wrong-log-mount
    [[ $(lsblk -dn -o SERIAL /dev/nvme1n1 | tr -d '[:space:]') == AWS22D22BE5C29CCA82A ]] || fail wrong-log-device
    # These read-only format-2 checks reject an old loaded pool, not just a
    # plausible receipt. The engine additionally verifies catalog checksums.
    local -a header frame root
    mapfile -t header < <(od --endian=little -An -v -tu8 -w8 -N48 "$device" | tr -d ' ')
    [[ ${header[*]} == "3552301408156735553 2 $capacity 134217728 269484032 1048576" ]] || fail unexpected-pool-superblock
    mapfile -t frame < <(od --endian=little -An -v -tu8 -w8 -j4104 -N32 "$device" | tr -d ' ')
    [[ ${frame[*]} == '1 0 57 1' ]] || fail pool-is-not-fresh-format
    mapfile -t root < <(od --endian=little -An -v -tu8 -w8 -j8192 -N56 "$device" | tr -d ' ')
    [[ ${root[*]} == '1 1 1 0 1 1 0' ]] || fail pool-has-nonempty-root
    [[ $(od --endian=little -An -tu8 -j12288 -N8 "$device" | tr -d '[:space:]') == 0 &&
       $(od --endian=little -An -tu8 -j134221824 -N8 "$device" | tr -d '[:space:]') == 0 ]] || fail pool-has-later-catalog
}

if [[ ${1:-} != --inside ]]; then
    [[ $# == 3 || $# == 4 ]] || { printf 'usage: bash %s YCSB_BINARY PREPARATION_RECEIPT EXISTING_EMPTY_RESULT_DIR [CACHE_BYTES=0|4096|8192|16384|32768|65536|131072|262144|524288|1048576|8388608]\n' "$0" >&2; exit 2; }
    page_cache_bytes=${4:-65536}
    case $page_cache_bytes in 0|4096|8192|16384|32768|65536|131072|262144|524288|1048576|8388608) ;; *) fail invalid-cache-bytes ;; esac
    binary=$(realpath -e "$1"); receipt=$(realpath -e "$2"); result=$(realpath -e "$3")
    [[ -x $binary && -f $binary && ! -L $3 && -d $result && ${result%/*} == /mnt/nvme1 &&
       ${result##*/} == axiom-raw-nvme2-5b-A1b.* && $result != *[[:space:]]* &&
       -z $(find "$result" -mindepth 1 -maxdepth 1 -print -quit) ]] || fail invalid-binary-or-nonempty-result-directory
    repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
    check_receipt "$receipt"
    sudo -n true || fail noninteractive-root-needed-for-read-only-open-user-check
    unit=axiom-ycsb-range-e-raw-nvme2-5b-A1b-$(date -u +%Y%m%dT%H%M%SZ).service
    cp -- "$binary" "$result/ycsb"
    cp -- "${BASH_SOURCE[0]}" "$result/runner.sh"
    cp -- "$repo/tests/storage_pool_ycsb.properties" "$result/workload.properties"
    cp -- "$repo/bench/sample_process_rss.sh" "$result/sample_process_rss.sh"
    cp -- "$repo/bench/sample_process_system_io.sh" "$result/sample_process_system_io.sh"
    cp -- "$receipt" "$result/preparation.env"
    git -C "$repo" diff --binary HEAD > "$result/source.diff"
    git -C "$repo" archive HEAD > "$result/source-head.tar"
    git -C "$repo" ls-files -z --others --exclude-standard -- CMakeLists.txt include src tests tools third_party/YCSB-cpp > "$result/untracked-source.list"
    tar -C "$repo" --null -T "$result/untracked-source.list" -cf "$result/untracked-source.tar"
    git -C "$repo" status --short > "$result/source.status"
    {
      printf 'repo=%s\nrepo_commit=%s\nsource_binary=%s\n' "$repo" "$(git -C "$repo" rev-parse HEAD)" "$binary"
      printf 'device=%s\nserial=%s\npool_capacity_bytes=%s\nrecords=5000000000\noperations=1000000000\nworkload_letter=A\nload_threads=16\nrun_threads=96\npage_cache_bytes=%s\n' "$device" "$serial" "$capacity" "$page_cache_bytes"
      printf 'preparation_is_outside_measurement=yes\nprofiling=cpu_io_250ms_iostat_1s_rss_250ms_no_perf\n'
    } > "$result/launch.env"
    (cd "$result" && sha256sum ycsb runner.sh workload.properties sample_process_rss.sh sample_process_system_io.sh preparation.env source.diff source-head.tar untracked-source.list untracked-source.tar source.status launch.env) > "$result/manifest.sha256"
    printf 'state=SUBMITTING\nunit=%s\nresult_dir=%s\nsubmitted_utc=%s\n' "$unit" "$result" "$(now)" > "$result/tracked-service.status"
    systemd-run --user --quiet --collect --unit="$unit" \
      --property=Type=exec --property=KillMode=control-group --property=TimeoutStopSec=30s \
      --property=LimitNOFILE=1048576 /usr/bin/bash "$result/runner.sh" --inside "$result" "$unit"
    service_pid=$(systemctl --user show "$unit" -p MainPID --value)
    [[ $service_pid =~ ^[1-9][0-9]*$ ]] || fail missing-service-main-pid
    printf 'unit=%s\nresult_dir=%s\nstatus=%s/tracked-service.status\nservice_pid=%s\n' "$unit" "$result" "$result" "$service_pid"
    exit 0
fi

[[ $# == 3 && $EUID != 0 ]] || fail invalid-service-invocation
result=$2; unit=$3
[[ -d $result && ! -L $result && $(realpath -e "$result") == "$result" &&
   ${result%/*} == /mnt/nvme1 && ${result##*/} == axiom-raw-nvme2-5b-A1b.* &&
   $unit =~ ^axiom-ycsb-range-e-raw-nvme2-5b-A1b-[0-9TZ]+\.service$ ]] || fail invalid-service-target
cd "$result"
exec >> "$result/service.log" 2>&1
service_pid=$$
service_ticks=$(ticks "$$")
[[ $(systemctl --user show "$unit" -p MainPID --value) == "$$" ]] || fail service-identity-mismatch
status=$result/tracked-service.status
{
    printf 'state=RUNNING\nunit=%s\nstarted_utc=%s\nresult_dir=%s\nservice_pid=%s\nservice_start_ticks=%s\n' "$unit" "$(now)" "$result" "$service_pid" "$service_ticks"
    printf 'runner_pid=%s\nrunner_start_ticks=%s\nrecords=5000000000\noperations=1000000000\nworkload_letter=A\nload_threads=16\nthreads=96\nphases=load run\n' "$$" "$(ticks "$$")"
} > "$status"
terminal=false
on_exit() {
    local rc=$?
    if [[ $(field preparation.env permission_restore) == yes ]]; then
        if [[ $(field preparation.env original_owner) == root:disk &&
              $(field preparation.env original_mode) == 0660 &&
              -b $device && ! -L $device &&
              $(lsblk -dn -o SERIAL "$device" | tr -d '[:space:]') == "$serial" ]]; then
            if sudo -n chown root:disk "$device" && sudo -n chmod 0660 "$device"; then
                printf 'permission_restore=PASS\n' >> "$status"
            else printf 'permission_restore=FAILED\n' >> "$status"; rc=1; terminal=false; fi
        else printf 'permission_restore=REFUSED_IDENTITY_MISMATCH\n' >> "$status"; rc=1; terminal=false; fi
    fi
    if [[ $terminal != true ]]; then printf 'state=FAILED\nexit=%s\nfinished_utc=%s\n' "$rc" "$(now)" >> "$status"; fi
    trap - EXIT; exit "$rc"
}
trap on_exit EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
sha256sum -c manifest.sha256
page_cache_bytes=$(field launch.env page_cache_bytes)
case $page_cache_bytes in 0|4096|8192|16384|32768|65536|131072|262144|524288|1048576|8388608) ;; *) fail invalid-frozen-cache-bytes ;; esac
printf 'page_cache_bytes=%s\n' "$page_cache_bytes" >> "$status"
check_receipt preparation.env
exec 9>/mnt/nvme1/.axiom-benchmark.lock
flock -n 9 || fail another-tracked-benchmark-owns-lock
check_device
lsblk -o NAME,TYPE,SIZE,SERIAL,MOUNTPOINTS "$device" > device.before.txt
printf 'phase=PREPARED\nupdated_utc=%s\n' "$(now)" > phase.status
export MALLOC_ARENA_MAX=16 AXIOM_TRLMAP_LAZY_SEGS=1 AXIOM_PACE_COMPENSATE=1
export AXIOM_WAL_FSYNC_MS=5 AXIOM_TRLMAP_PARALLEL_REMOVE=1 AXIOM_IO_SCHED_MODE=off
export AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1
export AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1
export AXIOM_ROUTE_STREAMING=1 AXIOM_PHASE_TRACE=1 AXIOM_FUSE_UPPER_COHORTS=0
export AXIOM_EXACT_COHORT_CARRY=1 AXIOM_SCAN_MERGE_ADMISSION=1 AXIOM_PRETERMINAL_FOLD=1
command=("$result/ycsb" -db axiom -threads 96 -P "$result/workload.properties"
    -p recordcount=5000000000 -p operationcount=1000000000 -p requestdistribution=zipfian -p status.interval=10
    -p readproportion=0.5 -p updateproportion=0.5 -p insertproportion=0 -p scanproportion=0 -p readmodifywriteproportion=0
    -p axiom.storage_backend=raw -p "axiom.storage_path=$device" -p "axiom.dbpath=$result/logical-db"
    -p "axiom.page_cache_bytes=$page_cache_bytes"
    -p axiom.routing_sample_ms=250 -p "axiom.routing_samples_path=$result/routing-samples.tsv"
    -p axiom.memory_sample_ms=250 -p "axiom.memory_samples_path=$result/memory-samples.tsv" -s -load -run)
printf '%q ' "${command[@]}" > command.txt; printf '\n' >> command.txt
env | rg '^(AXIOM_|MALLOC_ARENA_MAX=)' | sort > environment.txt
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
[[ -n $ycsb_pid ]] || fail cannot-bind-ycsb-pid
ycsb_ticks=$(ticks "$ycsb_pid")
printf 'ycsb_pid=%s\nycsb_start_ticks=%s\nwrapper_pid=%s\n' "$ycsb_pid" "$ycsb_ticks" "$wrapper_pid" >> "$status"
# No peak-prefix argument: this sampler only reads /proc/PID/status, never smaps.
bash sample_process_rss.sh "$ycsb_pid" "$result/fast-rss-samples.tsv" 250 > rss-sampler.log 2>&1 & rss_pid=$!
cpu_io_begin_us=${EPOCHREALTIME/./}
bash sample_process_system_io.sh "$ycsb_pid" "$ycsb_ticks" nvme2n1 "$result/cpu-io-samples.tsv" 250 > cpu-io-sampler.log 2>&1 & cpu_io_pid=$!
(
    phase=LOAD
    while [[ -r /proc/$ycsb_pid/stat && $(ticks "$ycsb_pid") == "$ycsb_ticks" ]]; do
        recent=$(tail -n 100 run.log)
        if [[ $recent == *'Run threads:'* || $recent == *'[READ: Count='* ]]; then phase=WORKLOAD_A; fi
        if [[ $recent == *'Run runtime(sec):'* ]]; then phase=CLEANUP; fi
        progress=$(awk '/operations;/ {last=$0} END {print last}' <<< "$recent")
        { printf 'phase=%s\nupdated_utc=%s\nycsb_pid=%s\nycsb_start_ticks=%s\nprogress=%s\n' "$phase" "$(now)" "$ycsb_pid" "$ycsb_ticks" "$progress"; } > phase.status.tmp
        mv phase.status.tmp phase.status
        sleep 5
    done
) > phase-observer.log 2>&1 & observer_pid=$!
set +e
wait "$wrapper_pid"; exit_code=$?
set -e
cpu_io_end_us=${EPOCHREALTIME/./}
for monitor in "$iostat_pid" "$rss_pid" "$observer_pid" "$cpu_io_pid"; do kill "$monitor" 2>/dev/null || true; wait "$monitor" 2>/dev/null || true; done
telemetry_ok=false
if [[ -f cpu-io-samples.tsv && ! -s cpu-io-sampler.log ]] &&
   awk -v first_us="$cpu_io_begin_us" -v end_us="$cpu_io_end_us" '
     BEGIN {FS="\t"}
     !/^#/ {if(++rows==1) columns=NF; else {if(NF!=columns) bad=1; if(rows==2) first=$2; last=$2}}
     END {exit !(rows>2 && !bad && first-first_us<5000000 && end_us-last<5000000)}' cpu-io-samples.tsv; then
    telemetry_ok=true
fi
printf 'cpu_io_telemetry_valid=%s\n' "$telemetry_ok" >> "$status"
validation=FAIL
if [[ $exit_code == 0 && $telemetry_ok == true ]] && validate run.log "$page_cache_bytes"; then validation=PASS; else [[ $exit_code != 0 ]] || exit_code=1; fi
{
    printf 'state=EXITED\nexit=%s\nvalidation=%s\nfinished_utc=%s\n' "$exit_code" "$validation" "$(now)"
    awk '/^(Load|Run) (runtime\(sec\)|throughput\(ops\/sec\)|operations\(ops\)|cleanup\(sec\)):/ {print}' run.log
} >> "$status"
printf 'phase=EXITED\nvalidation=%s\nupdated_utc=%s\n' "$validation" "$(now)" > phase.status
terminal=true
exit "$exit_code"
