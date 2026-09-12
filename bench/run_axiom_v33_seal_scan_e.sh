#!/usr/bin/env bash
# Run only inside an independent systemd --user controller with QUEUE_UNIT and
# REPO_ROOT set. Args: immutable candidate packet, existing empty queue dir.
# CANDIDATE_VERSION defaults to v33; set v34 (or another v[0-9]+ identifier)
# before freezing/launching a new controller. Queue directory must be named
# axiom-${CANDIDATE_VERSION}-seal-scan-e-queue.*; existing frozen copies do not change.
# Packet: ycsb, runner.sh, packet.env (ycsb_sha256 and runner_sha256).
# The owner builds/tests/freezes the packet; this script never builds or edits it.
# Sequential candidate gates: 100M load / 1M E, then 2B load / 200M E.
# No deletion, remount, TRIM, benchmark stop, extra calibration or perf capture.
# STOP_AFTER_CURRENT pauses advancement, never signals a child. Bind any stop
# request to that child's status/unit/PID/request UTC with stop_tracked_ycsb_run.sh.
set -Eeuo pipefail
export TZ=UTC

valid_version() { [[ ${1:-} =~ ^v[0-9]+$ ]]; }
candidate_version=${CANDIDATE_VERSION-v33}
valid_version "${candidate_version}" || {
    printf 'invalid CANDIDATE_VERSION: expected v followed only by digits\n' >&2; exit 2;
}
candidate_prefix=${candidate_version}-seal-scan-e
scan_merge_admission=${SCAN_MERGE_ADMISSION-0}
[[ ${scan_merge_admission} == 0 || ${scan_merge_admission} == 1 ]] || {
    printf 'invalid SCAN_MERGE_ADMISSION: expected 0 or 1\n' >&2; exit 2;
}

valid_summaries() {
    awk -v records="$1" -v operations="$2" '
        function value(key, text, token) {
            text=$0
            while (match(text, /[^ ]+=[^ ]+/)) {
                token=substr(text,RSTART,RLENGTH)
                if (index(token,key"=")==1) return substr(token,length(key)+2)
                text=substr(text,RSTART+RLENGTH)
            }
            return ""
        }
        function count(op, text) {
            text=$0
            if (!match(text,"\\[" op ": Count=[0-9]+")) return -1
            text=substr(text,RSTART,RLENGTH); sub(/^.*Count=/,"",text)
            return text+0
        }
        /^Load threads:/ {lt++; if ($3!=16) bad=1}
        /^Run threads:/ {rt++; if ($3!=96) bad=1; running=1}
        /^Load operations\(ops\):/ {loads++; if ($3!=records) bad=1}
        /^Run operations\(ops\):/ {runs++; if ($3!=operations) bad=1}
        /^Run cleanup\(sec\):/ {cleanups++; if ($3!~/^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || $3<0) bad=1}
        / operations;/ {
            if (!running && count("INSERT")>=0) loaded=count("INSERT")
            if (running) {if (count("SCAN")>=0) scanned=count("SCAN"); if (count("INSERT")>=0) inserted=count("INSERT")}
        }
        /^\[axiom-ycsb-read-failures\]/ {
            reads++; if (value("not_found")!="0" || value("get_error")!="0" || value("decode_error")!="0") bad=1
        }
        /^\[axiom-wal-sync\]/ {wal++; if (value("errors")!="0") bad=1}
        /^\[axiom-scan\] phase=foreground / {
            scan_summaries++; scan_count=value("scans"); adapter_scans=value("adapter_scans")
            if (value("scan_errors")!="0" || value("db_errors")!="0" || value("decode_errors")!="0" ||
                value("items")!=value("adapter_items")) bad=1
        }
        {
            text=$0
            while (match(text,/\[[A-Z_]+_FAILED: Count=[0-9]+/)) {
                token=substr(text,RSTART,RLENGTH); sub(/^.*Count=/,"",token)
                if (token+0!=0) bad=1
                text=substr(text,RSTART+RLENGTH)
            }
        }
        END {exit !(lt==1 && rt==1 && loads==1 && runs==1 && cleanups==1 &&
                    loaded==records && scanned>0 && inserted>0 && scanned+inserted==operations &&
                    reads>0 && wal>0 && scan_summaries==1 && scan_count==scanned && adapter_scans==scanned && !bad)}
    '
}
valid_memory() {
    awk -F'\t' '
        NR==1 {width=NF; for(i=1;i<=NF;i++) col[$i]=i
               if (!col["memtable_reserved_now"] || !col["memtable_reservation_limit"] ||
                   !col["physical_rss_reconciliation_gap_kib"]) bad=1; next}
        {rows++; if (NF!=width || $(col["memtable_reserved_now"])!~/^[0-9]+$/ ||
                     $(col["memtable_reservation_limit"])!~/^[0-9]+$/ ||
                     $(col["physical_rss_reconciliation_gap_kib"])!~/^-?[0-9]+$/ ||
                     $(col["memtable_reserved_now"])+0>$(col["memtable_reservation_limit"])+0 ||
                     $(col["physical_rss_reconciliation_gap_kib"])+0!=0) bad=1}
        END {exit !(rows>0 && !bad)}
    '
}
if [[ ${1:-} == --self-test ]]; then
    for version in v0 v33 v34 v12345; do valid_version "${version}"; done
    for version in '' 34 V34 v v34-extra v34/other 'v34 *' $'v34\n'; do
        if valid_version "${version}"; then exit 1; fi
    done
    fixture=$'Load threads: 16\n100000000 operations; [INSERT: Count=100000000 Avg=1]\nLoad operations(ops): 100000000\nRun threads: 96\n1000000 operations; [INSERT: Count=50000 Avg=1] [SCAN: Count=950000 Avg=1]\nRun operations(ops): 1000000\n[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0\n[axiom-wal-sync] errors=0\n[axiom-scan] phase=foreground scans=950000 adapter_scans=950000 items=47000000 adapter_items=47000000 scan_errors=0 db_errors=0 decode_errors=0\nRun cleanup(sec): 0.1'
    valid_summaries 100000000 1000000 <<< "${fixture}"
    if valid_summaries 2000000000 200000000 <<< "${fixture}"; then exit 1; fi
    for substitution in 'not_found=1' 'get_error=1' 'decode_error=1' 'scan_errors=1' 'db_errors=1' 'decode_errors=1' 'errors=1'; do
        key=${substitution%=*}
        if valid_summaries 100000000 1000000 <<< "${fixture/${key}=0/${substitution}}"; then exit 1; fi
    done
    if valid_summaries 100000000 1000000 <<< "${fixture/SCAN: Count=950000/SCAN: Count=949999}"; then exit 1; fi
    if valid_summaries 100000000 1000000 <<< "${fixture/adapter_scans=950000/adapter_scans=949999}"; then exit 1; fi
    if valid_summaries 100000000 1000000 <<< "${fixture}"$'\n[INSERT_FAILED: Count=1 Avg=1]'; then exit 1; fi
    memory=$'memtable_reserved_now\tmemtable_reservation_limit\tphysical_rss_reconciliation_gap_kib\n100\t100\t0'
    valid_memory <<< "${memory}"
    if valid_memory <<< "${memory/100$'\t'100/101$'\t'100}"; then exit 1; fi
    if valid_memory <<< "${memory%0}1"; then exit 1; fi
    if valid_memory <<< "${memory%0}missing"; then exit 1; fi
    printf 'PASS: candidate version, phase counts, successful E calls, error summaries, memory limits\n'
    exit 0
fi

[[ $# == 2 ]] || { printf 'usage: bash %s PACKET_DIR EXISTING_EMPTY_QUEUE_DIR | --self-test\n' "$0" >&2; exit 2; }
: "${QUEUE_UNIT:?set the controller .service name}"
: "${REPO_ROOT:?set the source repository}"
[[ ${QUEUE_UNIT} =~ ^[A-Za-z0-9_.@:-]+\.service$ ]] || exit 2
packet=$1; queue_dir=$2
for directory in "${packet}" "${queue_dir}"; do
    [[ -d ${directory} && ! -L ${directory} && ${directory%/*} == /mnt/nvme1 &&
       $(realpath -e -- "${directory}") == "${directory}" ]] || exit 2
done
[[ ${packet} != "${queue_dir}" && ${queue_dir##*/} == axiom-${candidate_prefix}-queue.* &&
   -z $(find "${queue_dir}" -mindepth 1 -maxdepth 1 -print -quit) ]] || exit 2
repo_root=$(realpath -e -- "${REPO_ROOT}")
binary=${packet}/ycsb; runner=${packet}/runner.sh; packet_env=${packet}/packet.env
for file in "${binary}" "${runner}" "${packet_env}"; do [[ -f ${file} && ! -L ${file} ]] || exit 2; done
[[ -x ${binary} && -x ${runner} ]] || exit 2
field() { awk -v key="$2" 'index($0,key"=")==1 {v=substr($0,length(key)+2)} END {print v}' "$1"; }
binary_sha=$(field "${packet_env}" ycsb_sha256); runner_sha=$(field "${packet_env}" runner_sha256)
[[ ${binary_sha} =~ ^[0-9a-f]{64}$ && ${runner_sha} =~ ^[0-9a-f]{64}$ ]] || exit 2
packet_env_sha=$(sha256sum -- "${packet_env}" | awk '{print $1}')
stage=; records=; expected_ops=; completed_stages=; child_unit=; run_dir=; child_status=
service_pid=; ycsb_pid=; observed_started=; service_ticks=; ycsb_ticks=; terminal=false
now() { date -u +%FT%TZ; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
publish() {
    local temporary
    temporary=$(mktemp "${queue_dir}/.queue.status.XXXXXXXX")
    {
        printf 'state=%s\nreason=%s\nupdated_utc=%s\nqueue_unit=%s\ncontroller_pid=%s\n' "$1" "$2" "$(now)" "${QUEUE_UNIT}" "$$"
        printf 'candidate_version=%s\n' "${candidate_version}"
        printf 'scan_merge_admission=%s\n' "${scan_merge_admission}"
        printf 'workload=E\nstage=%s\nrecords=%s\noperations=%s\ncompleted_stages=%s\nload_threads=16\nworkload_threads=96\n' "${stage}" "${records}" "${expected_ops}" "${completed_stages}"
        printf 'unit=%s\nresult_dir=%s\nstatus=%s\nservice_pid=%s\nycsb_pid=%s\nchild_started_utc=%s\n' "${child_unit}" "${run_dir}" "${child_status}" "${service_pid}" "${ycsb_pid}" "${observed_started}"
        printf 'service_start_ticks=%s\nycsb_start_ticks=%s\npacket=%s\nycsb=%s\nycsb_sha256=%s\nrunner_sha256=%s\n' "${service_ticks}" "${ycsb_ticks}" "${packet}" "${binary}" "${binary_sha}" "${runner_sha}"
        printf 'fiocal=disabled-missing-file\nstore_policy=retain-both\n'
    } > "${temporary}"
    mv -- "${temporary}" "${queue_dir}/queue.status"
}
fail() { terminal=true; publish FAILED "$*"; printf 'candidate FAILED: %s\n' "$*" >&2; exit 1; }
pause() { terminal=true; publish PAUSED "$1"; exit 0; }
on_signal() { terminal=true; publish PAUSED 'controller stopped; child not signaled'; exit "$1"; }
trap 'on_signal 143' TERM
trap 'on_signal 130' INT
trap 'rc=$?; if [[ ${terminal} != true ]]; then terminal=true; publish FAILED "unexpected controller exit ${rc}; preserve child/store"; fi' EXIT
mkdir -- "${queue_dir}/profiles"
cp -- "${packet_env}" "${queue_dir}/packet.env"
printf 'utc\tstage\tstate\trecords\toperations\tunit\tresult_dir\tstatus\tservice_pid\tycsb_pid\tdetail\n' > "${queue_dir}/manifest.tsv"
manifest() {
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$(now)" "${stage}" "$1" "${records}" "${expected_ops}" "${child_unit}" "${run_dir}" "${child_status}" "${service_pid}" "${ycsb_pid}" "$2" >> "${queue_dir}/manifest.tsv"
}
publish RUNNING initialized
extra_env='AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1 AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1 AXIOM_ROUTE_STREAMING=1 AXIOM_PHASE_TRACE=1 AXIOM_FUSE_UPPER_COHORTS=0 AXIOM_EXACT_COHORT_CARRY=1'
extra_env+=" AXIOM_SCAN_MERGE_ADMISSION=${scan_merge_admission}"
for stage in gate 2b; do
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-before-launch
    records=100000000; expected_ops=1000000
    if [[ ${stage} == 2b ]]; then records=2000000000; expected_ops=200000000; fi
    child_unit=; run_dir=; child_status=; service_pid=; ycsb_pid=; observed_started=; service_ticks=; ycsb_ticks=
    [[ $(sha256sum -- "${binary}" | awk '{print $1}') == "${binary_sha}" &&
       $(sha256sum -- "${runner}" | awk '{print $1}') == "${runner_sha}" &&
       $(sha256sum -- "${packet_env}" | awk '{print $1}') == "${packet_env_sha}" ]] || fail candidate-packet-changed
    mount_info=$(findmnt --mountpoint /mnt/nvme1 --noheadings --raw --output SOURCE,TARGET,FSTYPE,OPTIONS) || fail mount-query-failed
    [[ -n ${mount_info} && ${mount_info} != *$'\n'* ]] || fail ambiguous-mount
    read -r source target fstype options extra <<< "${mount_info}"
    [[ ${source} == /dev/nvme1n1 && ${target} == /mnt/nvme1 && ${fstype} == xfs && -n ${options} && -z ${extra} ]] || fail wrong-data-mount
    case ",${options}," in *,discard,*|*,discard=*,*) fail data-mount-has-discard ;; esac
    free_bytes=$(df -B1 --output=avail /mnt/nvme1 | awk 'NR==2 {print $1}')
    [[ ${free_bytes} =~ ^[0-9]+$ ]] && (( free_bytes>=600*1024*1024*1024 )) || fail less-than-600GiB-free
    [[ ! -e /mnt/nvme1/fio_frontier_test && ! -L /mnt/nvme1/fio_frontier_test ]] || fail unexpected-fiocal-file
    if pgrep -x 'ycsb|axiom-cpp|fio|db_bench|splinterdb_test' >/dev/null; then fail another-benchmark-process-present; fi
    manifest PREFLIGHT "mount=${mount_info};free_bytes=${free_bytes};fiocal=disabled;packet=${packet}"
    tag=${candidate_prefix}-${stage}-t96-E
    launch_log=${queue_dir}/${stage}.launcher.log; launch_utc=$(now)
    publish RUNNING launching
    if ! env RANGE_E_REPO_ROOT="${repo_root}" RANGE_E_YCSB="${binary}" \
        RANGE_E_TAG="${tag}" RANGE_E_ENGINE=axiom RANGE_E_DB_ROOT=/mnt/nvme1 \
        RANGE_E_RECORDS="${records}" RANGE_E_OPS="${expected_ops}" RANGE_E_THREADS=96 \
        RANGE_E_PHASES='load run' RANGE_E_WORKLOAD_LETTER=E RANGE_E_DIST=zipfian \
        RANGE_E_WORKLOAD="${repo_root}/third_party/YCSB-cpp/workloads/axiom-turtlekv-128b" \
        RANGE_E_REUSE_DB= RANGE_E_FOREGROUND=false RANGE_E_MIN_SCAN=1 RANGE_E_MAX_SCAN=100 \
        RANGE_E_SCAN_PROPORTION=0.95 RANGE_E_INSERT_PROPORTION=0.05 RANGE_E_MIN_FREE_GB=600 \
        RANGE_E_FIOCAL_DURATION=30 RANGE_E_FIOCAL_DEV_FILE=/mnt/nvme1/fio_frontier_test \
        RANGE_E_NOFILE=1048576 RANGE_E_AXIOM_PAGE_CACHE_MB=0 RANGE_E_AXIOM_FOLD_IDLE_MS=3000 \
        'RANGE_E_EXTRA_PROPS=-p axiom.fold_l0_min_runs=1 -p loadthreadcount=16 -p runthreadcount=96' RANGE_E_EXTRA_ENV="${extra_env}" \
        RANGE_E_PROFILE_ROOT="${queue_dir}/profiles" RANGE_E_PROFILE_MODE=light \
        RANGE_E_PROFILE_INTERVAL_MS=250 RANGE_E_PROFILE_DEVICE=nvme1n1 \
        bash "${runner}" > "${launch_log}" 2>&1; then fail "launcher failed; inspect ${launch_log}; preserve any child"; fi
    identity=$(awk '/^\[range-e-tracked\] / {print}' "${launch_log}")
    [[ ${identity} != *$'\n'* && ${identity} =~ ^\[range-e-tracked\]\ unit=([^[:space:]]+)\ result_dir=([^[:space:]]+)\ status=([^[:space:]]+)$ ]] || fail malformed-launch-identity
    child_unit=${BASH_REMATCH[1]}; run_dir=${BASH_REMATCH[2]}; child_status=${BASH_REMATCH[3]}
    [[ ${child_unit} == axiom-ycsb-range-e-${tag}-*.service && ${run_dir%/*} == /mnt/nvme1 &&
       ${run_dir##*/} == axiom-${tag}.* && ! -L ${run_dir} && $(realpath -e -- "${run_dir}") == "${run_dir}" &&
       ${child_status} == "${run_dir}/tracked-service.status" && ! -L ${child_status} ]] || fail unsafe-child-identity
    manifest LAUNCHED "${launch_log}"
    startup_ready=false
    for ((attempt=0; attempt<30; ++attempt)); do
        if [[ -f ${child_status} && $(field "${child_status}" state) == RUNNING &&
              $(field "${child_status}" unit) == "${child_unit}" && $(field "${child_status}" result_dir) == "${run_dir}" ]]; then
            service_pid=$(field "${child_status}" service_pid); observed_started=$(field "${child_status}" started_utc)
            info=$(systemctl --user show "${child_unit}" -p ActiveState -p MainPID) || fail startup-query-failed
            if [[ ${service_pid} =~ ^[1-9][0-9]*$ &&
                  ${observed_started} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
                  ( ${observed_started} == "${launch_utc}" || ${observed_started} > ${launch_utc} ) &&
                  $(awk -F= '$1=="ActiveState"{print $2}' <<< "${info}") == active &&
                  $(awk -F= '$1=="MainPID"{print $2}' <<< "${info}") == "${service_pid}" ]]; then
                service_ticks=$(ticks "${service_pid}"); startup_ready=true; break
            fi
        fi
        sleep 1
    done
    [[ ${startup_ready} == true ]] || fail child-startup-timeout
    drain_deadline=0
    while :; do
        [[ -f ${child_status} && ! -L ${child_status} && $(field "${child_status}" unit) == "${child_unit}" &&
           $(field "${child_status}" result_dir) == "${run_dir}" && $(field "${child_status}" service_pid) == "${service_pid}" &&
           $(field "${child_status}" started_utc) == "${observed_started}" ]] || fail changed-child-identity
        current_ycsb=$(field "${child_status}" ycsb_pid)
        [[ -z ${ycsb_pid} || ${current_ycsb} == "${ycsb_pid}" ]] || fail replaced-YCSB-PID
        if [[ -z ${ycsb_pid} && ${current_ycsb} =~ ^[1-9][0-9]*$ ]]; then
            [[ /proc/${current_ycsb}/exe -ef ${binary} ]] || fail wrong-child-binary
            ycsb_pid=${current_ycsb}; ycsb_ticks=$(ticks "${ycsb_pid}")
        fi
        for pair in "${service_pid}:${service_ticks}" "${ycsb_pid}:${ycsb_ticks}"; do
            pid=${pair%%:*}; expected_ticks=${pair#*:}
            [[ -z ${pid} || ! -e /proc/${pid} || $(ticks "${pid}") == "${expected_ticks}" ]] || fail reused-child-PID
        done
        state=$(field "${child_status}" state)
        [[ ${state} == RUNNING || ${state} == EXITED ]] || fail "unexpected child state ${state}"
        info=$(systemctl --user show "${child_unit}" -p LoadState -p ActiveState -p MainPID) || fail child-query-failed
        load_state=$(awk -F= '$1=="LoadState"{print $2}' <<< "${info}")
        active_state=$(awk -F= '$1=="ActiveState"{print $2}' <<< "${info}")
        main_pid=$(awk -F= '$1=="MainPID"{print $2}' <<< "${info}")
        if [[ ${active_state} == inactive && ${main_pid} == 0 && ${state} == EXITED &&
              ( ${load_state} == loaded || ${load_state} == not-found ) ]]; then break
        elif [[ ${load_state} == loaded && ${active_state} == active && ${main_pid} == "${service_pid}" ]]; then
            publish RUNNING child-active
        elif [[ ${load_state} == loaded && ${active_state} == deactivating && ${state} == EXITED &&
                ( ${main_pid} == 0 || ${main_pid} == "${service_pid}" ) ]]; then
            (( drain_deadline!=0 )) || drain_deadline=$((SECONDS+30))
            (( SECONDS<drain_deadline )) || fail child-deactivation-timeout
            publish RUNNING child-deactivating
        else fail "child not active or verified terminal: ${load_state}/${active_state}/${state}"; fi
        sleep 10
    done
    [[ $(field "${child_status}" exit) == 0 && $(field "${child_status}" profile_exit) == 0 ]] || fail child-or-profile-nonzero-exit
    finished=$(field "${child_status}" finished_utc)
    [[ ${finished} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
       ( ${finished} > ${observed_started} || ${finished} == "${observed_started}" ) ]] || fail invalid-finished-time
    for pid in "${service_pid}" "${ycsb_pid}"; do [[ ${pid} =~ ^[1-9][0-9]*$ && ! -e /proc/${pid} ]] || fail child-PID-remains-or-invalid; done
    for metric in load_seconds load_ops_per_sec run_seconds run_ops_per_sec; do
        value=$(field "${child_status}" "${metric}")
        [[ ${value} =~ ^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$ ]] &&
            awk -v value="${value}" 'BEGIN {exit !(value>0 && value<1e300)}' || fail "invalid ${metric}"
    done
    valid_summaries "${records}" "${expected_ops}" < "${run_dir}/run.log" || fail incomplete-or-failed-operation-summaries
    valid_memory < "${run_dir}/memory-samples.tsv" || fail invalid-memory-samples-or-cap-violation
    awk -F': *' '/^[[:space:]]*Exit status:/ {n++; value=$2} END {exit !(n==1 && value=="0")}' "${run_dir}/time.log" || fail time-exit-not-zero
    for phase in pre post; do [[ $(<"${run_dir}/fiocal-${phase}.log") == 'fiocal disabled' ]] || fail unexpected-fiocal-execution; done
    [[ -s ${run_dir}/routing-samples.tsv.scans.tsv ]] || fail missing-existing-scan-counter-stream
    cp -- "${child_status}" "${queue_dir}/${stage}.completed.status"
    completed_stages+=${completed_stages:+,}${stage}
    manifest SUCCESS "finished=${finished};store=${run_dir}/db retained;profile=$(field "${child_status}" profile_dir)"
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-successful-store-retained
done
terminal=true
publish COMPLETE 'candidate small E gate and 2B E workload verified; both stores and all evidence retained'
