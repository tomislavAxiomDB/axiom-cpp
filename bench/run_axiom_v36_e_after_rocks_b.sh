#!/usr/bin/env bash
# Independent systemd --user controller: wait for exact post-TRIM Rocks B,
# then root-recorded conditioning; run one fresh frozen-V36 2B load / 200M E.
# Args: immutable packet (ycsb, runner.sh, workload, packet.env), empty queue dir.
# QUEUE_UNIT and REPO_ROOT required. No gates, controls, builds or store deletion.
# Root creates queue/preconditioning.md and preconditioning.ready AFTER Rocks
# exits and actual pre-load TRIM; this controller only validates/waits, never trims.
# Never stop a child or launch a control. STOP_AFTER_CURRENT pauses only.
set -Eeuo pipefail
export TZ=UTC

valid_b_summaries() {
    awk -v engine="$1" '
        function value(key, i) {for (i=1;i<=NF;i++) if (index($i,key"=")==1) return substr($i,length(key)+2); return ""}
        function positive(x) {return x ~ /^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ && x+0>0 && x+0<1e300}
        /^Load threads:/ {lt++; if ($3!="16") bad=1}
        /^Run threads:/ {rt++; if ($3!="96") bad=1; running=1}
        /^Load operations\(ops\):/ {loads++; if ($3!="2000000000") bad=1}
        /^Run operations\(ops\):/ {runs++; if ($3!="2000000000") bad=1}
        /^Load runtime\(sec\):/ {lr++; if (!positive($3)) bad=1}
        /^Run runtime\(sec\):/ {rr++; if (!positive($3)) bad=1}
        /^Load throughput\(ops\/sec\):/ {lp++; if (!positive($3)) bad=1}
        /^Run throughput\(ops\/sec\):/ {rp++; if (!positive($3)) bad=1}
        /^Run cleanup\(sec\):/ {cleanup++; if ($3!~/^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || $3+0<0 || $3+0>=1e300) bad=1}
        /^\[axiom-ycsb-read-failures\]/ {
            reads++; if (value("not_found")!="0" || value("get_error")!="0" || value("decode_error")!="0") bad=1
        }
        /^\[axiom-wal-sync\]/ {wal++; if (value("errors")!="0") bad=1}
        /^\[axiom-scan\] phase=foreground / {
            scan_summaries++
            if (value("scans")!="0" || value("adapter_scans")!="0" || value("items")!="0" ||
                value("adapter_items")!="0" || value("scan_errors")!="0" || value("db_errors")!="0" ||
                value("decode_errors")!="0") bad=1
        }
        {
            heartbeat=match($0,/[0-9]+ operations;/)
            if (heartbeat) {
                total=substr($0,RSTART,RLENGTH); sub(/ .*/,"",total)
                delete counts; sum=0
            }
            rest=$0
            while (match(rest,/\[[A-Z_-]+: Count=[^ ]+/)) {
                token=substr(rest,RSTART,RLENGTH)
                op=token; sub(/^\[/,"",op); sub(/:.*/,"",op)
                n=token; sub(/^.*Count=/,"",n); sub(/\]$/,"",n)
                if (n!~/^[0-9]+$/) bad=1
                if (op ~ /[_-]FAILED$/ && n+0!=0) bad=1
                if (heartbeat) {
                    if (op in counts) bad=1
                    counts[op]=n+0; sum+=n+0
                    if (op !~ /[_-]FAILED$/ && op!="READ" && op!="UPDATE" && op!="INSERT" && n+0!=0) bad=1
                }
                rest=substr(rest,RSTART+RLENGTH)
            }
            if (heartbeat) {
                if (sum!=total+0) bad=1
                if (!running) {loaded=counts["INSERT"]+0; load_total=total+0}
                else {read=counts["READ"]+0; update=counts["UPDATE"]+0; insert=counts["INSERT"]+0; run_total=total+0}
            }
            if ($0 ~ /^ROCKS_STATE /) {
                bg_seen=0
                for (i=1;i<=NF;i++) if ($i ~ /^background_errors=/) {
                    bg_seen++; bg++; if ($i!="background_errors=0") bad=1
                }
                if (bg_seen!=1) bad=1
            }
        }
        END {
            common=(lt==1 && rt==1 && loads==1 && runs==1 && lr==1 && rr==1 && lp==1 && rp==1 && cleanup==1 &&
                    loaded==2000000000 && load_total==2000000000 && !bad)
            success=(read>0 && update>0 && insert==0 && read+update==2000000000 && run_total==2000000000)
            if (engine=="axiom") common=common && reads>0 && wal>0 && scan_summaries==1
            else if (engine=="rocks") common=common && bg>0
            else common=0
            exit !(common && success)
        }
    '
}

valid_e_summaries() {
    awk '
        function value(key, i) {for (i=1;i<=NF;i++) if (index($i,key"=")==1) return substr($i,length(key)+2); return ""}
        function positive(x) {return x ~ /^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ && x+0>0 && x+0<1e300}
        /^Load threads:/ {lt++; if ($3!="16") bad=1}
        /^Run threads:/ {rt++; if ($3!="96") bad=1; running=1}
        /^Load operations\(ops\):/ {loads++; if ($3!="2000000000") bad=1}
        /^Run operations\(ops\):/ {runs++; if ($3!="200000000") bad=1}
        /^Load runtime\(sec\):/ {lr++; if (!positive($3)) bad=1}
        /^Run runtime\(sec\):/ {rr++; if (!positive($3)) bad=1}
        /^Load throughput\(ops\/sec\):/ {lp++; if (!positive($3)) bad=1}
        /^Run throughput\(ops\/sec\):/ {rp++; if (!positive($3)) bad=1}
        /^Run cleanup\(sec\):/ {cleanup++; if ($3!~/^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || $3+0<0 || $3+0>=1e300) bad=1}
        /^\[axiom-ycsb-read-failures\]/ {
            reads++; if (value("not_found")!="0" || value("get_error")!="0" || value("decode_error")!="0") bad=1
        }
        /^\[axiom-wal-sync\]/ {wal++; if (value("errors")!="0") bad=1}
        /^\[axiom-scan\] phase=foreground / {
            scan_summaries++
            scan_count=value("scans"); adapter_scans=value("adapter_scans")
            items=value("items"); adapter_items=value("adapter_items")
            if (scan_count!~/^[0-9]+$/ || adapter_scans!~/^[0-9]+$/ ||
                items!~/^[0-9]+$/ || adapter_items!~/^[0-9]+$/ || items!=adapter_items ||
                value("scan_errors")!="0" || value("db_errors")!="0" || value("decode_errors")!="0") bad=1
        }
        {
            heartbeat=match($0,/[0-9]+ operations;/)
            if (heartbeat) {
                total=substr($0,RSTART,RLENGTH); sub(/ .*/,"",total)
                delete counts; sum=0
            }
            rest=$0
            while (match(rest,/\[[A-Z_-]+: Count=[^ ]+/)) {
                token=substr(rest,RSTART,RLENGTH)
                op=token; sub(/^\[/,"",op); sub(/:.*/,"",op)
                n=token; sub(/^.*Count=/,"",n); sub(/\]$/,"",n)
                if (n!~/^[0-9]+$/) bad=1
                if (op ~ /[_-]FAILED$/ && n+0!=0) bad=1
                if (heartbeat) {
                    if (op in counts) bad=1
                    counts[op]=n+0; sum+=n+0
                    if (op !~ /[_-]FAILED$/ && op!="SCAN" && op!="INSERT" && n+0!=0) bad=1
                }
                rest=substr(rest,RSTART+RLENGTH)
            }
            if (heartbeat) {
                if (sum!=total+0) bad=1
                if (!running) {loaded=counts["INSERT"]+0; load_total=total+0}
                else {scanned=counts["SCAN"]+0; inserted=counts["INSERT"]+0; run_total=total+0}
            }
            if ($0 ~ /^ROCKS_STATE /) {
                bg_seen=0
                for (i=1;i<=NF;i++) if ($i ~ /^background_errors=/) {
                    bg_seen++; bg++; if ($i!="background_errors=0") bad=1
                }
                if (bg_seen!=1) bad=1
            }
        }
        END {
            common=(lt==1 && rt==1 && loads==1 && runs==1 && lr==1 && rr==1 && lp==1 && rp==1 && cleanup==1 &&
                    loaded==2000000000 && load_total==2000000000 && !bad)
            success=(scanned>0 && inserted>0 && scanned+inserted==200000000 && run_total==200000000 &&
                     scan_count==scanned && adapter_scans==scanned && items>0)
            common=common && reads>0 && wal>0 && scan_summaries==1
            exit !(common && success)
        }
    '
}

# UTC inputs are data, never shell code. Calendar validity and quiet-time
# arithmetic are checked independently of lexical timestamp ordering.
valid_conditioning_times() {
    local finished=$1 completed=$2 not_before=$3 stamp finished_s completed_s not_before_s
    for stamp in "$finished" "$completed" "$not_before"; do
        [[ $stamp =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] || return 1
        [[ $(date -u -d "$stamp" +%FT%TZ 2>/dev/null) == "$stamp" ]] || return 1
    done
    finished_s=$(date -u -d "$finished" +%s) || return 1
    completed_s=$(date -u -d "$completed" +%s) || return 1
    not_before_s=$(date -u -d "$not_before" +%s) || return 1
    (( completed_s>=finished_s && not_before_s>=completed_s+60 ))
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
    prefix=$'Load threads: 16\n2000000000 operations; [INSERT: Count=2000000000 Avg=1]\nLoad runtime(sec): 1000\nLoad operations(ops): 2000000000\nLoad throughput(ops/sec): 2000000\nRun threads: 96\n'
    suffix=$'\nRun runtime(sec): 10000\nRun operations(ops): 2000000000\nRun throughput(ops/sec): 200000\nRun cleanup(sec): 0.1'
    calls='2000000000 operations; [READ: Count=1900000000 Avg=1] [UPDATE: Count=100000000 Avg=1]'
    diagnostics=$'\n[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0\n[axiom-wal-sync] errors=0\n[axiom-scan] phase=foreground scans=0 adapter_scans=0 items=0 adapter_items=0 scan_errors=0 db_errors=0 decode_errors=0'
    fixture=$prefix$calls$suffix$diagnostics
    rocks=$prefix$calls$suffix$'\nROCKS_STATE phase=cleanup_begin background_errors=0'
    valid_b_summaries axiom <<< "$fixture"
    valid_b_summaries rocks <<< "$rocks"
    for engine in axiom rocks; do
        text=$fixture; [[ $engine != rocks ]] || text=$rocks
        for failed in READ-FAILED READ_FAILED UPDATE-FAILED UPDATE_FAILED INSERT-FAILED INSERT_FAILED SCAN-FAILED SCAN_FAILED; do
            if valid_b_summaries "$engine" <<< "$text"$'\n['"$failed: Count=1 Avg=1]"; then exit 1; fi
            valid_b_summaries "$engine" <<< "$text"$'\n['"$failed: Count=0 Avg=0]"
        done
        for original in 'Load threads: 16' 'Run threads: 96' 'Load operations(ops): 2000000000' 'Run operations(ops): 2000000000'; do
            if valid_b_summaries "$engine" <<< "${text/${original}/${original% *} 1}"; then exit 1; fi
        done
        if valid_b_summaries "$engine" <<< "${text/READ: Count=1900000000/READ: Count=1899999999}"; then exit 1; fi
        if valid_b_summaries "$engine" <<< "${text/UPDATE: Count=100000000/INSERT: Count=100000000}"; then exit 1; fi
        if valid_b_summaries "$engine" <<< "${text/UPDATE: Count=100000000/SCAN: Count=100000000}"; then exit 1; fi
        if valid_b_summaries "$engine" <<< "$text"$'\nRun operations(ops): 2000000000'; then exit 1; fi
    done
    for key in not_found get_error decode_error errors scans adapter_scans items adapter_items scan_errors db_errors decode_errors; do
        if valid_b_summaries axiom <<< "${fixture/${key}=0/${key}=1}"; then exit 1; fi
    done
    if valid_b_summaries axiom <<< "$rocks" || valid_b_summaries rocks <<< "$fixture"; then exit 1; fi
    if valid_b_summaries rocks <<< "${rocks/background_errors=0/background_errors=1}"; then exit 1; fi
    memory=$'memtable_reserved_now\tmemtable_reservation_limit\tphysical_rss_reconciliation_gap_kib\n100\t100\t0'
    valid_memory <<< "$memory"
    if valid_memory <<< "${memory/100$'\t'100/101$'\t'100}"; then exit 1; fi
    if valid_memory <<< "${memory%0}1"; then exit 1; fi
    if valid_memory <<< "${memory%0}missing"; then exit 1; fi

    e_calls='200000000 operations; [SCAN: Count=190000000 Avg=1] [INSERT: Count=10000000 Avg=1]'
    e_suffix=${suffix/Run operations(ops): 2000000000/Run operations(ops): 200000000}
    e_diagnostics=$'\n[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0\n[axiom-wal-sync] errors=0\n[axiom-scan] phase=foreground scans=190000000 adapter_scans=190000000 items=9595000000 adapter_items=9595000000 scan_errors=0 db_errors=0 decode_errors=0'
    e_fixture=$prefix$e_calls$e_suffix$e_diagnostics
    valid_e_summaries <<< "$e_fixture"
    for failed in READ-FAILED READ_FAILED UPDATE-FAILED UPDATE_FAILED INSERT-FAILED INSERT_FAILED SCAN-FAILED SCAN_FAILED; do
        if valid_e_summaries <<< "$e_fixture"$'\n['"$failed: Count=1 Avg=1]"; then exit 1; fi
        valid_e_summaries <<< "$e_fixture"$'\n['"$failed: Count=0 Avg=0]"
    done
    for original in 'Load threads: 16' 'Run threads: 96' 'Load operations(ops): 2000000000' 'Run operations(ops): 200000000'; do
        if valid_e_summaries <<< "${e_fixture/${original}/${original% *} 1}"; then exit 1; fi
    done
    for key in not_found get_error decode_error errors scan_errors db_errors decode_errors; do
        if valid_e_summaries <<< "${e_fixture/${key}=0/${key}=1}"; then exit 1; fi
    done
    if valid_e_summaries <<< "${e_fixture/SCAN: Count=190000000/SCAN: Count=189999999}" ||
       valid_e_summaries <<< "${e_fixture/adapter_scans=190000000/adapter_scans=189999999}" ||
       valid_e_summaries <<< "${e_fixture/adapter_items=9595000000/adapter_items=9594999999}" ||
       valid_e_summaries <<< "${e_fixture/adapter_items=9595000000/adapter_items=missing}" ||
       valid_e_summaries <<< "${e_fixture/SCAN: Count=190000000/READ: Count=190000000}" ||
       valid_e_summaries <<< "$e_fixture"$'\nRun operations(ops): 200000000' ||
       valid_e_summaries <<< "$fixture"; then exit 1; fi
    valid_conditioning_times 2026-09-12T00:00:00Z 2026-09-12T00:00:10Z 2026-09-12T00:01:10Z
    valid_conditioning_times 2026-09-11T23:59:59Z 2026-09-12T00:00:00Z 2026-09-12T00:01:00Z
    if valid_conditioning_times 2026-09-12T00:00:00Z 2026-09-12T00:00:10Z 2026-09-12T00:01:09Z ||
       valid_conditioning_times 2026-09-12T00:00:11Z 2026-09-12T00:00:10Z 2026-09-12T00:01:10Z ||
       valid_conditioning_times 2026-09-12T00:00:00Z 2026-02-30T00:00:00Z 2026-09-12T00:01:10Z ||
       valid_conditioning_times 2026-09-12T00:00:00Z invalid 2026-09-12T00:01:10Z; then exit 1; fi
    printf 'PASS: Rocks 2B B; Axiom 2B/200M E engine/adapter counts, failures, memory; conditioning UTC and 60s quiet bound\n'
    exit 0
fi

[[ $# == 2 ]] || { printf 'usage: bash %s PACKET_DIR EXISTING_EMPTY_QUEUE_DIR | --self-test\n' "$0" >&2; exit 2; }
: "${QUEUE_UNIT:?set the real controller .service name}"
: "${REPO_ROOT:?set the source repository}"
[[ ${QUEUE_UNIT} =~ ^[A-Za-z0-9_.@:-]+\.service$ ]] || exit 2
packet=$1; queue_dir=$2
for directory in "${packet}" "${queue_dir}"; do
    [[ -d ${directory} && ! -L ${directory} && ${directory%/*} == /mnt/nvme1 &&
       $(realpath -e -- "${directory}") == "${directory}" ]] || exit 2
done
[[ ${packet} != "${queue_dir}" && ${queue_dir##*/} == axiom-v36-preterminal-e-queue.* &&
   -z $(find "${queue_dir}" -mindepth 1 -maxdepth 1 -print -quit) ]] || exit 2
repo_root=$(realpath -e -- "${REPO_ROOT}")
binary=${packet}/ycsb; runner=${packet}/runner.sh; workload_file=${packet}/workload; packet_env=${packet}/packet.env
preconditioning=${queue_dir}/preconditioning.md
conditioning_ready=${queue_dir}/preconditioning.ready
preconditioning_sha=; conditioning_ready_sha=; conditioning_not_before=
for file in "${binary}" "${runner}" "${workload_file}" "${packet_env}"; do [[ -f ${file} && ! -L ${file} ]] || exit 2; done
[[ -x ${binary} && -x ${runner} ]] || exit 2
field() { awk -v key="$2" 'index($0,key"=")==1 {v=substr($0,length(key)+2)} END {print v}' "$1"; }
hash() { sha256sum -- "$1" | awk '{print $1}'; }
binary_sha=$(field "${packet_env}" ycsb_sha256); runner_sha=$(field "${packet_env}" runner_sha256)
workload_sha=$(field "${packet_env}" workload_sha256); packet_env_sha=$(hash "${packet_env}")
[[ ${binary_sha} == ef871bfdeef8ee3271fd2e1f68c604edb65a92f711927310965f13931f40d01f && ${runner_sha} =~ ^[0-9a-f]{64}$ &&
   ${workload_sha} =~ ^[0-9a-f]{64}$ &&
   ${runner_sha} == 4c46eebb86e6886d62a45db399f6883c6e5bdf13e2015f513f7ac4d580e35256 &&
   ${workload_sha} == cfae50b05350e6a53c0bc9382c06dc2cddf792242bb43ee45fe0f5509f23a30d &&
   $(field "${packet_env}" engine) == axiom && $(field "${packet_env}" workload) == E &&
   $(field "${packet_env}" candidate) == v36-preterminal-fold &&
   $(field "${packet_env}" recordcount) == 2000000000 &&
   $(field "${packet_env}" operationcount) == 200000000 &&
   $(field "${packet_env}" load_threads) == 16 &&
   $(field "${packet_env}" workload_threads) == 96 &&
   $(field "${packet_env}" page_cache_bytes) == 0 &&
   $(field "${packet_env}" fold_idle_ms) == 3000 &&
   $(field "${packet_env}" fold_l0_min_runs) == 1 &&
   $(field "${packet_env}" scan_merge_admission) == 1 &&
   $(field "${packet_env}" preterminal_fold) == 1 &&
   $(field "${packet_env}" min_scan) == 1 && $(field "${packet_env}" max_scan) == 100 &&
   $(field "${packet_env}" scan_proportion) == 0.95 && $(field "${packet_env}" insert_proportion) == 0.05 &&
   $(field "${packet_env}" scanlengthdistribution) == uniform &&
   $(field "${packet_env}" request_distribution) == zipfian &&
   $(hash "${binary}") == "${binary_sha}" &&
   $(hash "${runner}") == "${runner_sha}" &&
   $(hash "${workload_file}") == "${workload_sha}" ]] || exit 2
now() { date -u +%FT%TZ; }
ticks() { awk '{sub(/^.*\) /,""); print $20}' "/proc/$1/stat"; }
controller_started=$(now); controller_ticks=$(ticks "$$")
[[ $(systemctl --user show "${QUEUE_UNIT}" -p MainPID --value) == "$$" ]] || {
    printf 'QUEUE_UNIT must own this controller PID\n' >&2; exit 2;
}
arm=E; distribution=zipfian; completed_stages=; child_unit=; run_dir=; child_status=; service_pid=; ycsb_pid=
observed_started=; service_ticks=; ycsb_ticks=; terminal=false
publish() {
    local temporary
    temporary=$(mktemp "${queue_dir}/.queue.status.XXXXXXXX")
    {
        printf 'state=%s\nreason=%s\nupdated_utc=%s\nqueue_unit=%s\ncontroller_pid=%s\n' "$1" "$2" "$(now)" "${QUEUE_UNIT}" "$$"
        printf 'controller_started_utc=%s\ncontroller_start_ticks=%s\n' "${controller_started}" "${controller_ticks}"
        printf 'engine=axiom\ncandidate_version=v36-preterminal-fold\npreterminal_fold=1\nscan_merge_admission=1\nworkload=E\nrequest_distribution=zipfian\ncompleted_stages=%s\n' "${completed_stages}"
        printf 'records=2000000000\noperations=200000000\nload_threads=16\nworkload_threads=96\nscan_proportion=0.95\ninsert_proportion=0.05\nmin_scan=1\nmax_scan=100\nscanlengthdistribution=uniform\n'
        printf 'unit=%s\nresult_dir=%s\nstatus=%s\nservice_pid=%s\nycsb_pid=%s\nchild_started_utc=%s\n' "${child_unit}" "${run_dir}" "${child_status}" "${service_pid}" "${ycsb_pid}" "${observed_started}"
        printf 'service_start_ticks=%s\nycsb_start_ticks=%s\npacket=%s\nycsb=%s\n' "${service_ticks}" "${ycsb_ticks}" "${packet}" "${binary}"
        printf 'ycsb_sha256=%s\nrunner_sha256=%s\nworkload_sha256=%s\npacket_env_sha256=%s\n' "${binary_sha}" "${runner_sha}" "${workload_sha}" "${packet_env_sha}"
        printf 'fiocal=disabled-missing-file\nstore_policy=retain-all\nprerequisite_queue=%s\npreconditioning_sha256=%s\nconditioning_ready_sha256=%s\nconditioning_not_before_utc=%s\n' "${prerequisite_queue:-}" "${preconditioning_sha}" "${conditioning_ready_sha}" "${conditioning_not_before}"
    } > "${temporary}"
    mv -- "${temporary}" "${queue_dir}/queue.status"
}
fail() { terminal=true; publish FAILED "$*"; printf 'Axiom V36 E FAILED: %s\n' "$*" >&2; exit 1; }
pause() { terminal=true; publish PAUSED "$1"; exit 0; }
on_signal() { terminal=true; publish PAUSED 'controller stopped; child not signaled'; exit "$1"; }
trap 'on_signal 143' TERM
trap 'on_signal 130' INT
trap 'rc=$?; if [[ ${terminal} != true ]]; then terminal=true; publish FAILED "unexpected controller exit ${rc}; preserve child/store"; fi' EXIT
mkdir -- "${queue_dir}/profiles"
cp -- "${packet_env}" "${queue_dir}/packet.env"
printf 'utc\tworkload\tstate\tunit\tresult_dir\tstatus\tservice_pid\tycsb_pid\tservice_start_ticks\tycsb_start_ticks\tchild_started_utc\tycsb_sha256\trunner_sha256\tworkload_sha256\tdetail\n' > "${queue_dir}/manifest.tsv"
manifest() {
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$(now)" "${arm}" "$1" "${child_unit}" "${run_dir}" "${child_status}" "${service_pid}" "${ycsb_pid}" "${service_ticks}" "${ycsb_ticks}" "${observed_started}" "${binary_sha}" "${runner_sha}" "${workload_sha}" "$2" >> "${queue_dir}/manifest.tsv"
}
no_benchmarks() {
    local rc
    if pgrep -x 'ycsb|axiom-cpp|fio|db_bench|splinterdb_test' >/dev/null; then return 1
    else rc=$?; [[ ${rc} == 1 ]]; fi
}
check_pid() {
    local pid=$1 expected=$2 actual
    [[ -n ${pid} && -e /proc/${pid} ]] || return 0
    actual=$(ticks "${pid}" 2>/dev/null) || { [[ ! -e /proc/${pid} ]]; return; }
    [[ ${actual} == "${expected}" ]]
}

# Only this already-running Rocks B is an acceptable prerequisite. The controller
# never stops it, changes its queue, launches a control, trims or removes a store.
prerequisite_queue=/mnt/nvme1/rocks-nodiscard-2b-bdf-queue.KHlK1Yb2
prerequisite_unit=axiom-ycsb-rocks-b-posttrim-controller-20260911T224211Z.service
prerequisite_pid=2460045
prerequisite_ticks=216547547
prerequisite_started=2026-09-11T22:42:28Z
prerequisite_result=/mnt/nvme1/axiom-rocks-nodiscard-2b-bdf-t96-B.20260911T224229Z.4Gyvf8
prerequisite_child_unit=axiom-ycsb-range-e-rocks-nodiscard-2b-bdf-t96-B-20260911T224229Z.service
prerequisite_service_pid=2460203
prerequisite_service_ticks=216547574
prerequisite_ycsb_pid=2460213
prerequisite_ycsb_ticks=216547576
prerequisite_child_started=2026-09-11T22:42:29Z
prerequisite_finished=

inactive_unit() {
    local info
    info=$(systemctl --user show "$1" -p LoadState -p ActiveState -p MainPID) || return 1
    [[ $(awk -F= '$1=="ActiveState"{print $2}' <<< "$info") == inactive &&
       $(awk -F= '$1=="MainPID"{print $2}' <<< "$info") == 0 &&
       $(awk -F= '$1=="LoadState"{print $2}' <<< "$info") =~ ^(loaded|not-found)$ ]]
}
prerequisite_absent() {
    inactive_unit "$prerequisite_unit" && inactive_unit "$prerequisite_child_unit" &&
        [[ ! -e /proc/$prerequisite_pid && ! -e /proc/$prerequisite_service_pid &&
           ! -e /proc/$prerequisite_ycsb_pid ]]
}
wait_for_rocks_b() {
    local previous_status=$prerequisite_queue/queue.status copied=$prerequisite_queue/B.completed.status
    local tracked=$prerequisite_result/tracked-service.status state completed info drain_deadline=0
    [[ -d $prerequisite_queue && ! -L $prerequisite_queue &&
       -d $prerequisite_result && ! -L $prerequisite_result ]] || fail missing-prerequisite-directory
    publish WAITING exact-Rocks-B
    manifest WAITING "queue=$prerequisite_queue;unit=$prerequisite_unit;pid=$prerequisite_pid;ticks=$prerequisite_ticks"
    while :; do
        [[ ! -e $queue_dir/STOP_AFTER_CURRENT && ! -L $queue_dir/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-before-prerequisite
        [[ -f $previous_status && ! -L $previous_status &&
           -f $tracked && ! -L $tracked ]] || fail missing-prerequisite-status
        [[ $(field "$previous_status" queue_unit) == "$prerequisite_unit" &&
           $(field "$previous_status" controller_pid) == "$prerequisite_pid" &&
           $(field "$previous_status" controller_start_ticks) == "$prerequisite_ticks" &&
           $(field "$previous_status" controller_started_utc) == "$prerequisite_started" &&
           $(field "$previous_status" engine) == rocks && $(field "$previous_status" arms) == B &&
           $(field "$previous_status" workload) == B && $(field "$previous_status" request_distribution) == zipfian &&
           $(field "$previous_status" records) == 2000000000 && $(field "$previous_status" operations) == 2000000000 &&
           $(field "$previous_status" load_threads) == 16 && $(field "$previous_status" workload_threads) == 96 &&
           $(field "$previous_status" unit) == "$prerequisite_child_unit" &&
           $(field "$previous_status" result_dir) == "$prerequisite_result" &&
           $(field "$previous_status" status) == "$tracked" &&
           $(field "$previous_status" service_pid) == "$prerequisite_service_pid" &&
           $(field "$previous_status" ycsb_pid) == "$prerequisite_ycsb_pid" &&
           $(field "$previous_status" service_start_ticks) == "$prerequisite_service_ticks" &&
           $(field "$previous_status" ycsb_start_ticks) == "$prerequisite_ycsb_ticks" &&
           $(field "$previous_status" child_started_utc) == "$prerequisite_child_started" &&
           $(field "$previous_status" ycsb_sha256) == 784bb372142e90de7008ac929e4f3b6bff21ca360466020fa829f9a2aae1dcea &&
           $(field "$previous_status" runner_sha256) == "$runner_sha" &&
           $(field "$previous_status" workload_sha256) == "$workload_sha" ]] || fail changed-Rocks-B-prerequisite-identity
        [[ $(field "$tracked" unit) == "$prerequisite_child_unit" &&
           $(field "$tracked" result_dir) == "$prerequisite_result" &&
           $(field "$tracked" service_pid) == "$prerequisite_service_pid" &&
           $(field "$tracked" ycsb_pid) == "$prerequisite_ycsb_pid" &&
           $(field "$tracked" started_utc) == "$prerequisite_child_started" &&
           $(field "$tracked" records) == 2000000000 && $(field "$tracked" operations) == 2000000000 &&
           $(field "$tracked" threads) == 96 && $(field "$tracked" phases) == 'load run' ]] || fail changed-Rocks-child-identity
        check_pid "$prerequisite_pid" "$prerequisite_ticks" &&
            check_pid "$prerequisite_service_pid" "$prerequisite_service_ticks" &&
            check_pid "$prerequisite_ycsb_pid" "$prerequisite_ycsb_ticks" || fail reused-prerequisite-PID
        state=$(field "$previous_status" state); completed=$(field "$previous_status" completed_arms)
        case $state in
            RUNNING)
                [[ -z $completed || $completed == B ]] || fail Rocks-queue-advanced-past-B
                info=$(systemctl --user show "$prerequisite_unit" -p ActiveState -p MainPID) || fail prerequisite-systemd-query-failed
                if [[ ! -e /proc/$prerequisite_pid ||
                      $(awk -F= '$1=="ActiveState"{print $2}' <<< "$info") != active ||
                      $(awk -F= '$1=="MainPID"{print $2}' <<< "$info") != "$prerequisite_pid" ]]; then
                    # COMPLETE can be atomically published between our reads.
                    [[ $(field "$previous_status" state) == COMPLETE ]] || fail Rocks-controller-not-active-before-completion
                    continue
                fi
                case $(field "$tracked" state) in
                    RUNNING)
                        info=$(systemctl --user show "$prerequisite_child_unit" -p ActiveState -p MainPID) || fail prerequisite-child-systemd-query-failed
                        if [[ $(awk -F= '$1=="ActiveState"{print $2}' <<< "$info") != active ||
                              $(awk -F= '$1=="MainPID"{print $2}' <<< "$info") != "$prerequisite_service_pid" ]]; then
                            [[ $(field "$tracked" state) == EXITED ]] || fail Rocks-child-not-active-before-exit
                        fi
                        ;;
                    EXITED)
                        (( drain_deadline!=0 )) || drain_deadline=$((SECONDS+30))
                        (( SECONDS<drain_deadline )) || fail Rocks-controller-completion-timeout
                        ;;
                    *) fail invalid-Rocks-child-state ;;
                esac
                ;;
            COMPLETE)
                [[ $completed == B ]] || fail Rocks-B-not-complete
                if prerequisite_absent; then break; fi
                (( drain_deadline!=0 )) || drain_deadline=$((SECONDS+30))
                (( SECONDS<drain_deadline )) || fail prerequisite-terminal-process-drain-timeout
                ;;
            *) fail "Rocks prerequisite state $state; no Axiom launched" ;;
        esac
        publish WAITING exact-Rocks-B
        sleep 10
    done
    [[ -f $copied && ! -L $copied ]] || fail missing-Rocks-B-completion
    cmp -s -- "$copied" "$tracked" || fail Rocks-B-completion-copy-mismatch
    [[ $(field "$copied" state) == EXITED && $(field "$copied" exit) == 0 ]] || fail unsuccessful-Rocks-B-completion
    prerequisite_finished=$(field "$copied" finished_utc)
    [[ $prerequisite_finished =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ &&
       $(date -u -d "$prerequisite_finished" +%FT%TZ 2>/dev/null) == "$prerequisite_finished" &&
       $prerequisite_finished > $prerequisite_child_started ]] || fail invalid-Rocks-finished-time
    valid_b_summaries rocks < "$prerequisite_result/run.log" || fail invalid-Rocks-B-operation-summaries
    awk '/^\[rocksdb\] WaitForCompact\(flush=true,close_db=true\)/ {n++; if ($NF!="status=OK") bad=1} END {exit !(n==1 && !bad)}' "$prerequisite_result/run.log" || fail Rocks-B-cleanup-not-successful
    awk -F': *' '/^[[:space:]]*Exit status:/ {n++; value=$2} END {exit !(n==1 && value=="0")}' "$prerequisite_result/time.log" || fail Rocks-B-time-exit-not-zero
    for phase in pre post; do [[ $(<"$prerequisite_result/fiocal-${phase}.log") == 'fiocal disabled' ]] || fail unexpected-prerequisite-fiocal; done
    no_benchmarks || fail benchmark-present-after-Rocks-completion
    cp -- "$previous_status" "$queue_dir/rocks-B.queue.status"
    cp -- "$copied" "$queue_dir/rocks-B.completed.status"
    manifest PREREQUISITE_COMPLETE 'exact Rocks B success; controller and child inactive; all pinned PIDs absent'
}

# preconditioning.ready is a strict key=value release record, never sourced.
# Root writes the marker only after real TRIM, binding its record to this queue
# and every prerequisite identity below. Neither absence nor waiting triggers I/O.
ready_matches() { [[ $(field "$conditioning_ready" "$1") == "$2" ]]; }
validate_conditioning() {
    local completed completed_s
    [[ -f $conditioning_ready && ! -L $conditioning_ready &&
       -f $preconditioning && ! -L $preconditioning && -s $preconditioning ]] || fail missing-conditioning-record
    awk '{
        if ($0!~/^[a-z][a-z0-9_]*=/) bad=1
        key=$0; sub(/=.*/,"",key); if (seen[key]++) bad=1
    } END {exit bad}' "$conditioning_ready" || fail malformed-or-duplicate-conditioning-field
    ready_matches version 1 &&
        ready_matches queue_unit "$QUEUE_UNIT" &&
        ready_matches queue_dir "$queue_dir" &&
        ready_matches candidate_ycsb_sha256 "$binary_sha" &&
        ready_matches prerequisite_queue "$prerequisite_queue" &&
        ready_matches prerequisite_unit "$prerequisite_unit" &&
        ready_matches prerequisite_pid "$prerequisite_pid" &&
        ready_matches prerequisite_start_ticks "$prerequisite_ticks" &&
        ready_matches prerequisite_started_utc "$prerequisite_started" &&
        ready_matches prerequisite_result_dir "$prerequisite_result" &&
        ready_matches prerequisite_child_unit "$prerequisite_child_unit" &&
        ready_matches prerequisite_service_pid "$prerequisite_service_pid" &&
        ready_matches prerequisite_service_start_ticks "$prerequisite_service_ticks" &&
        ready_matches prerequisite_ycsb_pid "$prerequisite_ycsb_pid" &&
        ready_matches prerequisite_ycsb_start_ticks "$prerequisite_ycsb_ticks" &&
        ready_matches prerequisite_child_started_utc "$prerequisite_child_started" &&
        ready_matches prerequisite_finished_utc "$prerequisite_finished" &&
        ready_matches trim_exit 0 || fail conditioning-record-identity-mismatch
    preconditioning_sha=$(field "$conditioning_ready" preconditioning_sha256)
    [[ $preconditioning_sha =~ ^[0-9a-f]{64}$ &&
       $(hash "$preconditioning") == "$preconditioning_sha" ]] || fail conditioning-record-hash-mismatch
    completed=$(field "$conditioning_ready" conditioning_complete_utc)
    conditioning_not_before=$(field "$conditioning_ready" not_before_utc)
    valid_conditioning_times "$prerequisite_finished" "$completed" "$conditioning_not_before" || fail invalid-conditioning-times-or-quiet-bound
    completed_s=$(date -u -d "$completed" +%s)
    (( $(date -u +%s)>=completed_s )) || fail conditioning-completion-is-in-future
    conditioning_ready_sha=$(hash "$conditioning_ready")
}
wait_for_conditioning() {
    local ready_seen=false not_before_s
    manifest WAITING 'await root-recorded real TRIM and >=60s quiet release; no conditioning performed by controller'
    while :; do
        [[ ! -e $queue_dir/STOP_AFTER_CURRENT && ! -L $queue_dir/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-before-conditioning
        prerequisite_absent && no_benchmarks || fail benchmark-or-prerequisite-present-during-conditioning-wait
        if [[ $ready_seen == false ]]; then
            if [[ -e $conditioning_ready || -L $conditioning_ready ]]; then
                validate_conditioning
                ready_seen=true
                not_before_s=$(date -u -d "$conditioning_not_before" +%s)
                manifest CONDITIONING_VERIFIED "record_sha=$preconditioning_sha;ready_sha=$conditioning_ready_sha;not_before=$conditioning_not_before"
            fi
        fi
        if [[ $ready_seen == true ]]; then
            [[ -f $conditioning_ready && ! -L $conditioning_ready &&
               -f $preconditioning && ! -L $preconditioning &&
               $(hash "$conditioning_ready") == "$conditioning_ready_sha" &&
               $(hash "$preconditioning") == "$preconditioning_sha" ]] || fail conditioning-record-changed
            if (( $(date -u +%s)>=not_before_s )); then break; fi
            publish WAITING conditioning-quiet-period
        else
            publish WAITING root-preconditioning-ready
        fi
        sleep 10
    done
}

extra_env='AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0 AXIOM_RUNMETA_PRUNE_SYNC=0 AXIOM_SCAN_PROGRESS=1 AXIOM_SCAN_DEFER_COVERED=1 AXIOM_PUBLISHED_SORT_SMALL_LEAVES=1 AXIOM_PACE_COALESCE=1 AXIOM_ROUTE_INNER_PARALLEL=1 AXIOM_ROUTE_STREAMING=1 AXIOM_PHASE_TRACE=1 AXIOM_FUSE_UPPER_COHORTS=0 AXIOM_EXACT_COHORT_CARRY=1 AXIOM_SCAN_MERGE_ADMISSION=1 AXIOM_PRETERMINAL_FOLD=1'

wait_for_rocks_b
wait_for_conditioning
for arm in E; do
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT && ! -L ${queue_dir}/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-before-launch
    distribution=zipfian
    child_unit=; run_dir=; child_status=; service_pid=; ycsb_pid=; observed_started=; service_ticks=; ycsb_ticks=
    for file in "${binary}" "${runner}" "${workload_file}" "${packet_env}" "${preconditioning}" "${conditioning_ready}"; do [[ -f ${file} && ! -L ${file} ]] || fail changed-packet-file; done
    [[ $(hash "${binary}") == "${binary_sha}" && $(hash "${runner}") == "${runner_sha}" &&
       $(hash "${workload_file}") == "${workload_sha}" && $(hash "${packet_env}") == "${packet_env_sha}" &&
       $(hash "${preconditioning}") == "${preconditioning_sha}" &&
       $(hash "${conditioning_ready}") == "${conditioning_ready_sha}" ]] || fail frozen-packet-changed
    prerequisite_absent || fail Rocks-prerequisite-active-before-launch
    mount_info=$(findmnt --mountpoint /mnt/nvme1 --noheadings --raw --output SOURCE,TARGET,FSTYPE,OPTIONS) || fail mount-query-failed
    [[ -n ${mount_info} && ${mount_info} != *$'\n'* ]] || fail ambiguous-mount
    read -r source target fstype options extra <<< "${mount_info}"
    [[ ${source} == /dev/nvme1n1 && ${target} == /mnt/nvme1 && ${fstype} == xfs && -n ${options} && -z ${extra} ]] || fail wrong-data-mount
    case ",${options}," in *,discard,*|*,discard=*,*) fail data-mount-has-discard ;; esac
    case ",${options}," in *,rw,*) ;; *) fail data-mount-not-writable ;; esac
    free_bytes=$(df -B1 --output=avail /mnt/nvme1 | awk 'NR==2 {print $1}')
    [[ ${free_bytes} =~ ^[0-9]+$ ]] && (( free_bytes>=600*1024*1024*1024 )) || fail less-than-600GiB-free
    [[ ! -e /mnt/nvme1/fio_frontier_test && ! -L /mnt/nvme1/fio_frontier_test ]] || fail unexpected-fiocal-file
    no_benchmarks || fail another-benchmark-process-present-or-query-failed
    manifest PREFLIGHT "mount=${mount_info};free_bytes=${free_bytes};fiocal=disabled;stores=retained"
    tag=v36-preterminal-2b-t96-${arm}
    launch_log=${queue_dir}/${arm}.launcher.log; launch_utc=$(now)
    publish RUNNING launching
    if ! env RANGE_E_REPO_ROOT="${repo_root}" RANGE_E_YCSB="${binary}" \
        RANGE_E_TAG="${tag}" RANGE_E_ENGINE=axiom RANGE_E_DB_ROOT=/mnt/nvme1 \
        RANGE_E_RECORDS=2000000000 RANGE_E_OPS=200000000 RANGE_E_THREADS=96 \
        RANGE_E_PHASES='load run' RANGE_E_WORKLOAD_LETTER="${arm}" RANGE_E_DIST="${distribution}" \
        RANGE_E_MIN_SCAN=1 RANGE_E_MAX_SCAN=100 RANGE_E_SCAN_PROPORTION=0.95 RANGE_E_INSERT_PROPORTION=0.05 \
        RANGE_E_WORKLOAD="${workload_file}" RANGE_E_REUSE_DB= RANGE_E_FOREGROUND=false RANGE_E_MIN_FREE_GB=600 \
        RANGE_E_FIOCAL_DEV_FILE=/mnt/nvme1/fio_frontier_test RANGE_E_FIOCAL_DURATION=30 \
        RANGE_E_NOFILE=1048576 RANGE_E_AXIOM_PAGE_CACHE_MB=0 RANGE_E_AXIOM_FOLD_IDLE_MS=3000 \
        RANGE_E_EXTRA_PROPS="-p axiom.fold_l0_min_runs=1 -p loadthreadcount=16 -p runthreadcount=96" \
        RANGE_E_EXTRA_ENV="${extra_env}" RANGE_E_PROFILE_ROOT="${queue_dir}/profiles" \
        RANGE_E_PROFILE_MODE=light RANGE_E_PROFILE_INTERVAL_MS=250 RANGE_E_PROFILE_DEVICE=nvme1n1 \
        bash "${runner}" > "${launch_log}" 2>&1; then
        fail "launcher failed; inspect ${launch_log}; preserve any submitted child"
    fi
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
            info=$(systemctl --user show "${child_unit}" -p ActiveState -p MainPID) || fail startup-systemd-query-failed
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
    [[ $(hash "${run_dir}/runner.sh") == "${runner_sha}" &&
       $(field "${run_dir}/launch.env" engine) == axiom && $(field "${run_dir}/launch.env" workload_letter) == "${arm}" &&
       $(field "${run_dir}/launch.env" request_distribution) == "${distribution}" &&
       $(field "${run_dir}/launch.env" ycsb_sha256) == "${binary_sha}" &&
       $(field "${run_dir}/launch.env" records) == 2000000000 &&
       $(field "${run_dir}/launch.env" operations) == 200000000 &&
       $(field "${run_dir}/launch.env" threads) == 96 &&
       $(field "${run_dir}/launch.env" phases) == 'load run' &&
       $(field "${run_dir}/launch.env" scan_proportion) == 0.95 &&
       $(field "${run_dir}/launch.env" insert_proportion) == 0.05 &&
       $(field "${run_dir}/launch.env" min_scan) == 1 && $(field "${run_dir}/launch.env" max_scan) == 100 &&
       $(field "${run_dir}/launch.env" axiom_page_cache_mb) == 0 &&
       $(field "${run_dir}/launch.env" axiom_fold_idle_ms) == 3000 &&
       $(field "${run_dir}/launch.env" extra_env) == "${extra_env}" &&
       $(field "${run_dir}/launch.env" extra_props) == '-p axiom.fold_l0_min_runs=1 -p loadthreadcount=16 -p runthreadcount=96' &&
       -z $(field "${run_dir}/launch.env" reuse_db) ]] || fail child-launch-config-mismatch
    drain_deadline=0
    while :; do
        [[ -f ${child_status} && ! -L ${child_status} && $(field "${child_status}" unit) == "${child_unit}" &&
           $(field "${child_status}" result_dir) == "${run_dir}" && $(field "${child_status}" service_pid) == "${service_pid}" &&
           $(field "${child_status}" started_utc) == "${observed_started}" &&
           $(field "${child_status}" records) == 2000000000 && $(field "${child_status}" operations) == 200000000 &&
           $(field "${child_status}" threads) == 96 && $(field "${child_status}" phases) == 'load run' ]] || fail changed-child-identity-or-scale
        current_ycsb=$(field "${child_status}" ycsb_pid)
        [[ -z ${ycsb_pid} || ${current_ycsb} == "${ycsb_pid}" ]] || fail replaced-YCSB-PID
        if [[ -z ${ycsb_pid} && ${current_ycsb} =~ ^[1-9][0-9]*$ ]]; then
            [[ /proc/${current_ycsb}/exe -ef ${binary} ]] || fail wrong-child-binary
            ycsb_pid=${current_ycsb}; ycsb_ticks=$(ticks "${ycsb_pid}")
            manifest PINNED 'child executable and process start identities verified'
        fi
        check_pid "${service_pid}" "${service_ticks}" && check_pid "${ycsb_pid}" "${ycsb_ticks}" || fail reused-child-PID
        state=$(field "${child_status}" state)
        [[ ${state} == RUNNING || ${state} == EXITED ]] || fail "unexpected child state ${state}"
        info=$(systemctl --user show "${child_unit}" -p LoadState -p ActiveState -p MainPID) || fail child-systemd-query-failed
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
    no_benchmarks || fail benchmark-process-present-after-completion
    for metric in load_seconds load_ops_per_sec run_seconds run_ops_per_sec; do
        value=$(field "${child_status}" "${metric}")
        [[ ${value} =~ ^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$ ]] &&
            awk -v value="${value}" 'BEGIN {exit !(value>0 && value<1e300)}' || fail "invalid ${metric}"
    done
    valid_e_summaries < "${run_dir}/run.log" || fail incomplete-or-failed-operation-summaries
    valid_memory < "${run_dir}/memory-samples.tsv" || fail invalid-memory-accounting
    [[ -s ${run_dir}/routing-samples.tsv.scans.tsv ]] || fail missing-scan-counter-stream
    awk -F': *' '/^[[:space:]]*Exit status:/ {n++; value=$2} END {exit !(n==1 && value=="0")}' "${run_dir}/time.log" || fail time-exit-not-zero
    for phase in pre post; do [[ $(<"${run_dir}/fiocal-${phase}.log") == 'fiocal disabled' ]] || fail unexpected-fiocal-execution; done
    cp -- "${child_status}" "${queue_dir}/${arm}.completed.status"
    completed_stages=${arm}
    manifest SUCCESS "finished=${finished};store=${run_dir}/db retained;load_ops_s=$(field "${child_status}" load_ops_per_sec);run_ops_s=$(field "${child_status}" run_ops_per_sec)"
    publish RUNNING arm-complete-store-retained
    [[ ! -e ${queue_dir}/STOP_AFTER_CURRENT && ! -L ${queue_dir}/STOP_AFTER_CURRENT ]] || pause STOP_AFTER_CURRENT-successful-store-retained
done
terminal=true
publish COMPLETE "Axiom V36 pre-terminal E verified: 2B successful loads, 200M scan/insert transactions, matching engine/adapter scans, clean exits and memory accounting; all stores retained"
