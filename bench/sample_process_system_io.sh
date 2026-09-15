#!/usr/bin/env bash
# Read-only 100/250 ms raw counters, PID-reuse protected. No per-thread walks,
# smaps, perf, external counters, device reads, or privileges. Only sleep forks
# per sample; all counter reads, timestamps and TSV output are Bash builtins.
# Divide counter deltas by CLK_TCK and elapsed seconds for CPU core equivalents.
# Keep idle, iowait and steal separate. Guest time is already in user/nice.
# Device sector counters are always in 512-byte units. /proc/uptime provides
# a monotonic elapsed clock at 10 ms resolution; UTC microseconds align phases.
set -euo pipefail
export LC_ALL=C TZ=UTC
fail() { printf 'cpu/io sampler: %s\n' "$*" >&2; exit 1; }
parse_process() {
    local raw=$1
    read -r -a process_fields <<< "${raw##*) }"
    [[ ${#process_fields[@]} -ge 22 && ${process_fields[19]} =~ ^[0-9]+$ ]]
}
parse_cpu() {
    local raw=$1
    read -r -a cpu_fields <<< "$raw"
    [[ ${cpu_fields[0]} == cpu && ${#cpu_fields[@]} -ge 9 ]] || return 1
    cpu=("${cpu_fields[@]:1}")
}
if [[ ${1:-} == --self-test ]]; then
    parse_process '123 (name with ) parentheses) S 1 2 3 4 5 6 7 8 9 10 111 222 13 14 15 16 333 18 444 555 666'
    [[ ${process_fields[11]} == 111 && ${process_fields[12]} == 222 &&
       ${process_fields[17]} == 333 && ${process_fields[19]} == 444 &&
       ${process_fields[21]} == 666 ]] || fail process-stat-field-offsets
    parse_cpu 'cpu 100 2 30 400 5 6 7 8 9 10'
    [[ ${cpu[0]} == 100 && ${cpu[3]} == 400 && ${cpu[4]} == 5 && ${cpu[9]} == 10 ]] || fail system-cpu-field-offsets
    printf 'PASS process-stat offsets and embedded parentheses; no sampling or devices touched\n'
    exit 0
fi
[[ $# == 5 ]] || fail 'usage: PID EXPECTED_START_TICKS BLOCK_NAME FRESH_OUTPUT INTERVAL_MS(100|250)'
pid=$1; expected_ticks=$2; block=$3; output=$4; interval_ms=$5
[[ $pid =~ ^[1-9][0-9]*$ && $expected_ticks =~ ^[1-9][0-9]*$ &&
   $block =~ ^nvme[0-9]+n[0-9]+$ ]] || fail invalid-identity
[[ $interval_ms == 100 || $interval_ms == 250 ]] || fail invalid-interval
[[ ! -e $output && ! -L $output && -d ${output%/*} ]] || fail output-must-be-fresh
[[ -r /sys/class/block/$block/stat ]] || fail missing-device-counters
clk_tck=$(getconf CLK_TCK)
page_bytes=$(getconf PAGESIZE)
read -r online_cpus < /sys/devices/system/cpu/online
parse_process "$(< "/proc/$pid/stat")" || fail malformed-initial-process-stat
[[ ${process_fields[19]} == "$expected_ticks" ]] || fail initial-process-identity-mismatch
printf -v sleep_seconds '0.%03d' "$interval_ms"
sequence=0
set -o noclobber
exec 3> "$output"
printf '# pid=%s start_ticks=%s device=%s clk_tck=%s page_bytes=%s online_cpus=%s interval_ms=%s sector_bytes=512\n' \
    "$pid" "$expected_ticks" "$block" "$clk_tck" "$page_bytes" "$online_cpus" "$interval_ms" >&3
printf '%s\n' $'sequence\tunix_us\tuptime_seconds\tcapture_us\tpid\tstart_ticks\tproc_user_ticks\tproc_system_ticks\tproc_threads\tproc_rss_pages\tcpu_user_ticks\tcpu_nice_ticks\tcpu_system_ticks\tcpu_idle_ticks\tcpu_iowait_ticks\tcpu_irq_ticks\tcpu_softirq_ticks\tcpu_steal_ticks\tcpu_guest_ticks\tcpu_guest_nice_ticks\tdev_reads\tdev_reads_merged\tdev_read_sectors\tdev_read_ms\tdev_writes\tdev_writes_merged\tdev_write_sectors\tdev_write_ms\tdev_inflight\tdev_io_ms\tdev_weighted_io_ms' >&3
while [[ -r /proc/$pid/stat ]]; do
    before=${EPOCHREALTIME/./}
    read -r uptime_seconds _ < /proc/uptime
    if ! { IFS= read -r process_raw < "/proc/$pid/stat"; } 2>/dev/null; then break; fi
    parse_process "$process_raw" || fail malformed-process-stat
    [[ ${process_fields[19]} == "$expected_ticks" ]] || fail process-identity-changed
    [[ ${process_fields[0]} != Z ]] || break
    IFS= read -r cpu_raw < /proc/stat
    parse_cpu "$cpu_raw" || fail malformed-system-cpu
    read -r -a disk < "/sys/class/block/$block/stat"
    [[ ${#disk[@]} -ge 11 ]] || fail malformed-device-counters
    after=${EPOCHREALTIME/./}
    row=("$sequence" "$before" "$uptime_seconds" "$((after-before))" "$pid" "$expected_ticks"
        "${process_fields[11]}" "${process_fields[12]}" "${process_fields[17]}" "${process_fields[21]}"
        "${cpu[0]}" "${cpu[1]}" "${cpu[2]}" "${cpu[3]}" "${cpu[4]}" "${cpu[5]}" "${cpu[6]}" "${cpu[7]}" "${cpu[8]:-0}" "${cpu[9]:-0}"
        "${disk[0]}" "${disk[1]}" "${disk[2]}" "${disk[3]}" "${disk[4]}" "${disk[5]}" "${disk[6]}" "${disk[7]}" "${disk[8]}" "${disk[9]}" "${disk[10]}")
    printf -v line '%s\t' "${row[@]}"
    printf '%s\n' "${line%$'\t'}" >&3
    sequence=$((sequence+1))
    sleep "$sleep_seconds"
done
