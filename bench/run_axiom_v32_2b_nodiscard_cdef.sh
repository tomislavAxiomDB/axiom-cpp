#!/usr/bin/env bash
# Run in an independent systemd --user controller service, with QUEUE_UNIT and
# REPO_ROOT set. Each benchmark owns its own tracked service/cgroup. TERM/INT
# stops only this controller; stop a child separately with stop_tracked_ycsb_run.sh.
# STOP_AFTER_CURRENT pauses advancement without signaling the current child.
# Resume C/D/E/F only after the nodiscard remount. Completed A/B results remain
# in their original queue; this controller neither reruns nor credits those arms.
set -Eeuo pipefail
export TZ=UTC
[[ $# == 1 ]] || { printf 'usage: bash %s EXISTING_EMPTY_QUEUE_DIR\n' "$0" >&2; exit 2; }
: "${QUEUE_UNIT:?set the real controller .service name}"
: "${REPO_ROOT:?set the source repository}"
[[ ${QUEUE_UNIT} =~ ^[A-Za-z0-9_.@:-]+\.service$ ]] || exit 2
queue_dir=$1
[[ -d ${queue_dir} && ! -L ${queue_dir} &&
   $(realpath -e -- "${queue_dir}") == "${queue_dir}" &&
   ${queue_dir%/*} == /mnt/nvme1 &&
   ${queue_dir##*/} == axiom-v32-nodiscard-cdef-2b-queue.* ]] || exit 2
[[ -z $(find "${queue_dir}" -mindepth 1 -maxdepth 1 -print -quit) ]] || {
    printf 'queue directory must be empty: %s\n' "${queue_dir}" >&2; exit 2;
}
repo_root=$(realpath -e -- "${REPO_ROOT}")
binary=/mnt/nvme1/axiom-streaming-v32-lazy-batch-engine.Mfrczku4/ycsb
binary_sha=73e2b0c9c965d797b03b0ae56ba49d7736d3def90eb218f30ca1f74995cca0dc
baseline_commit=8007c24
arm=; child_unit=; run_dir=; child_status=; service_pid=; ycsb_pid=
expected_ops=; terminal=false; completed_arms=
now() { date -u +%FT%TZ; }
# Tracked status appends terminal values. Never source it or take the first state.
field() { awk -v key="$2" 'index($0,key"=")==1 {v=substr($0,length(key)+2)} END {print v}' "$1"; }
publish() {
    local temporary
    temporary=$(mktemp "${queue_dir}/.queue.status.XXXXXXXX")
    {
        printf 'state=%s\nreason=%s\nupdated_utc=%s\nqueue_unit=%s\ncontroller_pid=%s\n' \
            "$1" "$2" "$(now)" "${QUEUE_UNIT}" "$$"
        printf 'workload=%s\nrecords=2000000000\noperations=%s\ncompleted_arms=%s\n' \
            "${arm}" "${expected_ops}" "${completed_arms}"
        printf 'load_threads=16\nworkload_threads=96\n'
        printf 'unit=%s\nresult_dir=%s\nstatus=%s\nservice_pid=%s\nycsb_pid=%s\n' \
            "${child_unit}" "${run_dir}" "${child_status}" "${service_pid}" "${ycsb_pid}"
        printf 'child_started_utc=%s\n' "${observed_started:-}"
        printf 'ycsb=%s\nycsb_sha256=%s\nbaseline_commit=%s\n' "${binary}" "${binary_sha}" "${baseline_commit}"
    } > "${temporary}"
    mv -- "${temporary}" "${queue_dir}/queue.status"
}
fail() { terminal=true; publish FAILED "$*"; printf 'queue FAILED: %s\n' "$*" >&2; exit 1; }
pause() { terminal=true; publish PAUSED "$1"; exit 0; }
on_signal() { terminal=true; publish PAUSED 'controller stopped; child not signaled'; exit "$1"; }
trap 'on_signal 143' TERM
trap 'on_signal 130' INT
trap 'rc=$?; if [[ ${terminal} != true ]]; then terminal=true; publish FAILED "unexpected controller exit ${rc}; preserve child/store"; fi' EXIT
mkdir -- "${queue_dir}/profiles"
printf 'utc\tworkload\tstate\trecords\toperations\tunit\tresult_dir\tstatus\tservice_pid\tycsb_pid\tdetail\n' > "${queue_dir}/manifest.tsv"
manifest() {
    printf '%s\t%s\t%s\t2000000000\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$(now)" "${arm}" "$1" "${expected_ops}" "${child_unit}" "${run_dir}" \
        "${child_status}" "${service_pid}" "${ycsb_pid}" "$2" >> "${queue_dir}/manifest.tsv"
}
publish RUNNING initialized
extra_env='AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1 AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1 AXIOM_ROUTE_STREAMING=1 AXIOM_PHASE_TRACE=1 AXIOM_FUSE_UPPER_COHORTS=0 AXIOM_EXACT_COHORT_CARRY=1'
for arm in C D E F; do
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT ]] || pause 'STOP_AFTER_CURRENT before launch'
    child_unit=; run_dir=; child_status=; service_pid=; ycsb_pid=
    expected_ops=2000000000
    [[ ${arm} != E ]] || expected_ops=200000000
    [[ -x ${binary} && $(sha256sum -- "${binary}" | awk '{print $1}') == "${binary_sha}" ]] || fail binary-hash-mismatch
    # Absence of "discard" is the XFS default; findmnt need not print "nodiscard".
    # Inspect the exact mount, not whichever parent filesystem covers this path.
    mount_info=$(findmnt --mountpoint /mnt/nvme1 --noheadings --raw \
        --output SOURCE,TARGET,FSTYPE,OPTIONS) || fail mount-query-failed
    [[ -n ${mount_info} && ${mount_info} != *$'\n'* ]] || fail ambiguous-mount
    read -r mount_source mount_target mount_fstype mount_options mount_extra <<< "${mount_info}"
    [[ ${mount_source} == /dev/nvme1n1 && ${mount_target} == /mnt/nvme1 &&
       ${mount_fstype} == xfs && -n ${mount_options} && -z ${mount_extra} ]] || fail wrong-data-mount
    case ",${mount_options}," in
        *,discard,*|*,discard=*,*) fail data-mount-has-discard ;;
    esac
    free_bytes=$(df -B1 --output=avail /mnt/nvme1 | awk 'NR==2 {print $1}')
    [[ ${free_bytes} =~ ^[0-9]+$ ]] && (( free_bytes >= 600 * 1024 * 1024 * 1024 )) || fail 'less than600GiB free'
    manifest MOUNT_VERIFIED "source=${mount_source};target=${mount_target};fstype=${mount_fstype};options=${mount_options};free_bytes=${free_bytes}"
    distribution=zipfian
    [[ ${arm} != D ]] || distribution=latest
    publish RUNNING launching
    launch_log=${queue_dir}/${arm}.launcher.log
    if ! env RANGE_E_REPO_ROOT="${repo_root}" RANGE_E_YCSB="${binary}" \
        RANGE_E_TAG="v32-nodiscard-cdef-2b-t96-${arm}" RANGE_E_ENGINE=axiom RANGE_E_DB_ROOT=/mnt/nvme1 \
        RANGE_E_RECORDS=2000000000 RANGE_E_OPS="${expected_ops}" RANGE_E_THREADS=96 \
        RANGE_E_PHASES='load run' RANGE_E_WORKLOAD_LETTER="${arm}" \
        RANGE_E_WORKLOAD="${repo_root}/third_party/YCSB-cpp/workloads/axiom-turtlekv-128b" \
        RANGE_E_DIST="${distribution}" RANGE_E_REUSE_DB= RANGE_E_FOREGROUND=false \
        RANGE_E_MIN_SCAN=1 RANGE_E_MAX_SCAN=100 RANGE_E_SCAN_PROPORTION=0.95 RANGE_E_INSERT_PROPORTION=0.05 \
        RANGE_E_MIN_FREE_GB=600 RANGE_E_FIOCAL_DURATION=30 RANGE_E_FIOCAL_DEV_FILE=/mnt/nvme1/fio_frontier_test \
        RANGE_E_NOFILE=1048576 RANGE_E_AXIOM_PAGE_CACHE_MB=0 RANGE_E_AXIOM_FOLD_IDLE_MS=3000 \
        'RANGE_E_EXTRA_PROPS=-p axiom.fold_l0_min_runs=1 -p loadthreadcount=16 -p runthreadcount=96' RANGE_E_EXTRA_ENV="${extra_env}" \
        RANGE_E_PROFILE_ROOT="${queue_dir}/profiles" RANGE_E_PROFILE_MODE=light \
        RANGE_E_PROFILE_INTERVAL_MS=250 RANGE_E_PROFILE_DEVICE=nvme1n1 \
        bash "${repo_root}/bench/run_ycsb_range_e.sh" > "${launch_log}" 2>&1; then
        fail "launcher failed; inspect ${launch_log}; preserve any submitted child"
    fi
    identity=$(awk '/^\[range-e-tracked\] / {print}' "${launch_log}")
    [[ ${identity} != *$'\n'* && ${identity} =~ ^\[range-e-tracked\]\ unit=([^[:space:]]+)\ result_dir=([^[:space:]]+)\ status=([^[:space:]]+)$ ]] || fail malformed-launch-identity
    child_unit=${BASH_REMATCH[1]}; run_dir=${BASH_REMATCH[2]}; child_status=${BASH_REMATCH[3]}
    [[ ${child_unit} == axiom-ycsb-range-e-v32-nodiscard-cdef-2b-t96-${arm}-*.service &&
       ${run_dir%/*} == /mnt/nvme1 && ${run_dir##*/} == axiom-v32-nodiscard-cdef-2b-t96-${arm}.* &&
       ! -L ${run_dir} && $(realpath -e -- "${run_dir}") == "${run_dir}" &&
       ${child_status} == "${run_dir}/tracked-service.status" && ! -L ${child_status} ]] || fail unsafe-child-identity
    manifest LAUNCHED "${launch_log}"
    seen_active=false; observed_service_pid=; observed_ycsb_pid=; observed_started=; deactivation_deadline=0
    # The launch acknowledgement can precede the child's initial status write
    # and Type=exec activation. Allow only a bounded startup grace period.
    startup_ready=false
    for ((startup_attempt=0; startup_attempt<30; ++startup_attempt)); do
        if [[ -f ${child_status} && $(field "${child_status}" state) == RUNNING &&
              $(field "${child_status}" unit) == "${child_unit}" &&
              $(field "${child_status}" result_dir) == "${run_dir}" ]]; then
            service_pid=$(field "${child_status}" service_pid)
            observed_started=$(field "${child_status}" started_utc)
            startup_info=$(systemctl --user show "${child_unit}" -p ActiveState -p MainPID) || fail startup-unit-query-failed
            if [[ ${service_pid} =~ ^[1-9][0-9]*$ &&
                  ${observed_started} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
                  $(awk -F= '$1=="ActiveState"{print $2}' <<< "${startup_info}") == active &&
                  $(awk -F= '$1=="MainPID"{print $2}' <<< "${startup_info}") == "${service_pid}" ]]; then
                startup_ready=true; observed_service_pid=${service_pid}; break
            fi
        fi
        sleep 1
    done
    [[ ${startup_ready} == true ]] || fail child-startup-timeout
    while :; do
        [[ -f ${child_status} ]] || fail missing-child-status
        [[ $(field "${child_status}" unit) == "${child_unit}" &&
           $(field "${child_status}" result_dir) == "${run_dir}" ]] || fail changed-child-identity
        state=$(field "${child_status}" state)
        service_pid=$(field "${child_status}" service_pid)
        ycsb_pid=$(field "${child_status}" ycsb_pid)
        [[ -z ${observed_service_pid} || ${service_pid} == "${observed_service_pid}" ]] || fail replaced-service-PID
        [[ -z ${observed_ycsb_pid} || ${ycsb_pid} == "${observed_ycsb_pid}" ]] || fail replaced-YCSB-PID
        [[ $(field "${child_status}" started_utc) == "${observed_started}" ]] || fail replaced-start-time
        [[ ! ${ycsb_pid} =~ ^[1-9][0-9]*$ ]] || observed_ycsb_pid=${ycsb_pid}
        unit_info=$(systemctl --user show "${child_unit}" -p LoadState -p ActiveState -p MainPID) || fail systemd-query-failed
        load_state=$(awk -F= '$1=="LoadState"{print $2}' <<< "${unit_info}")
        active_state=$(awk -F= '$1=="ActiveState"{print $2}' <<< "${unit_info}")
        main_pid=$(awk -F= '$1=="MainPID"{print $2}' <<< "${unit_info}")
        if [[ ${load_state} == loaded && ${active_state} == active ]]; then
            [[ ${service_pid} =~ ^[1-9][0-9]*$ && ${main_pid} == "${service_pid}" ]] || fail active-PID-mismatch
            seen_active=true; observed_service_pid=${service_pid}
        elif [[ ${active_state} == inactive && ${main_pid} == 0 && ${state} == EXITED && ${seen_active} == true ]]; then
            [[ ${load_state} == loaded || ${load_state} == not-found ]] || fail unknown-terminal-unit
            break
        elif [[ ${load_state} == loaded && ${active_state} == deactivating &&
                ${state} == EXITED && ${seen_active} == true &&
                $(field "${child_status}" exit) == 0 &&
                ( ${main_pid} == 0 || ${main_pid} == "${observed_service_pid}" ) ]]; then
            terminal_finished=$(field "${child_status}" finished_utc)
            [[ ${terminal_finished} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] || fail unfinished-deactivation
            (( deactivation_deadline != 0 )) || deactivation_deadline=$((SECONDS + 30))
            (( SECONDS < deactivation_deadline )) || fail deactivation-timeout
            publish RUNNING child-deactivating
            sleep 1
            continue
        else
            fail "child not active or verified terminal: ${load_state}/${active_state}/${state}"
        fi
        [[ ${state} == RUNNING || ${state} == EXITED ]] || fail "unexpected child state ${state}"
        publish RUNNING child-active
        sleep 10
    done
    [[ $(field "${child_status}" exit) == 0 ]] || fail child-nonzero-exit
    finished=$(field "${child_status}" finished_utc)
    started=$(field "${child_status}" started_utc)
    [[ ${finished} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
       ${started} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
       ( ${finished} > ${started} || ${finished} == "${started}" ) ]] || fail missing-terminal-timestamps
    for pid in "${service_pid}" "${ycsb_pid}"; do
        [[ ${pid} =~ ^[1-9][0-9]*$ && ! -e /proc/${pid} ]] || fail 'recorded child PID remains or is invalid'
    done
    [[ $(field "${child_status}" profile_exit) == 0 ]] || fail profile-not-successful
    for metric in load_seconds load_ops_per_sec run_seconds run_ops_per_sec; do
        value=$(field "${child_status}" "${metric}")
        [[ ${value} =~ ^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$ ]] &&
            awk -v value="${value}" 'BEGIN {exit !(value>0 && value<1e300)}' || fail "invalid ${metric}"
    done
    # Exact final summaries, not progress heartbeats. YCSB counts attempted
    # operations, so require the adapter's zero-error cleanup reports as well.
    awk -F': *' -v wanted="${expected_ops}" '
        function zero(key) {return $0 ~ ("(^| )" key "=0( |$)")}
        /^Load operations\(ops\):/ {load=$2; loads++}
        /^Run operations\(ops\):/ {run=$2; runs++}
        /^\[axiom-ycsb-read-failures\]/ {
            reads++; if (!zero("not_found") || !zero("get_error") || !zero("decode_error")) bad=1
        }
        /^\[axiom-wal-sync\]/ {wal++; if (!zero("errors")) bad=1}
        /^\[axiom-scan\] phase=foreground / {
            scans++; if (!zero("scan_errors") || !zero("db_errors") || !zero("decode_errors")) bad=1
        }
        END {exit !(loads==1 && runs==1 && load=="2000000000" && run==wanted &&
                    reads>0 && wal>0 && scans>0 && !bad)}
    ' "${run_dir}/run.log" || fail incomplete-operation-summaries
    cp -- "${child_status}" "${queue_dir}/${arm}.completed.status"
    completed_arms+=${arm}
    manifest SUCCESS "finished=${finished};profile=$(field "${child_status}" profile_dir)"
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT ]] || pause 'STOP_AFTER_CURRENT; successful store retained'
    if [[ ${arm} != F ]]; then
        # Recheck identity and liveness immediately before this irreversible,
        # exact-target cleanup. Failed/paused children never reach this branch.
        db=${run_dir}/db
        [[ ! -L ${run_dir} && ! -L ${db} && -d ${db} &&
           $(realpath -e -- "${db}") == "${db}" && ${db%/*} == "${run_dir}" &&
           $(field "${child_status}" result_dir) == "${run_dir}" &&
           ! -e /proc/${service_pid} && ! -e /proc/${ycsb_pid} ]] || fail unsafe-cleanup-target
        unit_info=$(systemctl --user show "${child_unit}" -p ActiveState -p MainPID) || fail cleanup-unit-query-failed
        [[ $(awk -F= '$1=="ActiveState"{print $2}' <<< "${unit_info}") == inactive &&
           $(awk -F= '$1=="MainPID"{print $2}' <<< "${unit_info}") == 0 ]] || fail cleanup-unit-not-inactive
        publish RUNNING removing-successful-store
        manifest CLEANUP_STARTED "irrecoverable removal authorized for ${db}"
        rm -r -- "${db}" || fail 'successful-store cleanup failed; no advancement'
        manifest CLEANED "irrecoverable removal of ${db}; logs/profiles/binary retained"
        printf 'Removed completed %s store irrecoverably: %s\n' "${arm}" "${db}"
    else
        manifest RETAINED "final successful store ${run_dir}/db"
    fi
done
terminal=true
publish COMPLETE 'remaining four arms C D E F succeeded; prior A/B results retained separately; final F store retained'
