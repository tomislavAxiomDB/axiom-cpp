#!/usr/bin/env bash
# Profile the current 100M/16-thread Axiom load without changing its memory
# geometry.  This is intentionally a normal foreground command: no tmux,
# daemon, or interactive sudo prompt is involved.
set -o pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "${repo_root}" || exit 1

record_count=${1:-100000000}
threads=${2:-16}
profile_seconds=${AXIOM_PROFILE_SECONDS:-35}
profile_start_ops=${AXIOM_PROFILE_START_OPS:-10000000}
target_root=${AXIOM_PROFILE_TARGET_ROOT:-${repo_root}/build}
profile_device=${AXIOM_PROFILE_DEVICE_NAME:-}
adaptive_shards=${AXIOM_ADAPTIVE_MEMTABLE_SHARDS:-true}
fused_l0=${AXIOM_FUSED_L0_PROMOTION:-false}
coalesced_l0=${AXIOM_COALESCED_L0_FLUSH:-false}

if [[ ! ${record_count} =~ ^[1-9][0-9]*$ ]] ||
   [[ ! ${threads} =~ ^[1-9][0-9]*$ ]] ||
   [[ ! ${profile_seconds} =~ ^[1-9][0-9]*$ ]] ||
   [[ ! ${profile_start_ops} =~ ^[0-9]+$ ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS]\n' "$0" >&2
  exit 2
fi

for command_name in perf pidstat iostat ps awk findmnt lsblk; do
  if ! command -v "${command_name}" >/dev/null 2>&1; then
    printf 'missing required profiling command: %s\n' "${command_name}" >&2
    exit 2
  fi
done

# Prefer passwordless sudo even when unprivileged sampling is permitted.  An
# unprivileged capture on the AWS kernel retained kernel IPs but not their
# names, turning 31.6% of CPU into anonymous addresses.  -n makes this
# incapable of stopping for a password prompt.  Hosts without sudo can still
# profile if their perf_event policy permits it, but may lack kernel symbols.
perf_command=()
perf_uses_sudo=0
if sudo -n perf stat -e task-clock -- true >/dev/null 2>&1; then
  perf_command=(sudo -n perf)
  perf_uses_sudo=1
elif perf stat -e task-clock -- true >/dev/null 2>&1; then
  perf_command=(perf)
else
  printf '%s\n' \
    'perf is unavailable both directly and through passwordless sudo.' >&2
  exit 2
fi

# Do not spend time rebuilding before discovering that this execution context
# cannot collect the requested profile. The perf capability check above is the
# true prerequisite for this script; compilation follows only after it passes.
if [[ ! -d third_party/YCSB-cpp/build-axiom ]]; then
  printf '%s\n' 'missing Axiom YCSB build directory' >&2
  exit 2
fi
cmake --build third_party/YCSB-cpp/build-axiom -j"$(nproc)" || exit $?

binary=third_party/YCSB-cpp/build-axiom/ycsb
if [[ ! -x ${binary} ]]; then
  printf 'missing Axiom YCSB binary; build it first: %s\n' "${binary}" >&2
  exit 2
fi

mkdir -p "${target_root}"
if [[ -z ${profile_device} ]]; then
  target_source=$(findmnt -no SOURCE -T "${target_root}" 2>/dev/null || true)
  if [[ -n ${target_source} ]]; then
    profile_device=$(lsblk -ndo PKNAME "${target_source}" 2>/dev/null | head -n 1)
    if [[ -z ${profile_device} ]]; then
      profile_device=$(basename "${target_source}")
    fi
  fi
fi

tag="axiom-constraint-profile-$(date -u +%Y%m%dT%H%M%SZ)-$$"
out="bench/results/${tag}"
target="${target_root}/${tag}.db"
load_log="${out}/load-${record_count}.log"
status_file="${out}/load-${record_count}.status"
perf_data="${out}/oncpu.data"
mkdir -p "${out}"

gate_pid=
ycsb_pid=
pidstat_pid=
iostat_pid=
wchan_pid=

stop_children()
{
  local child
  for child in "${pidstat_pid}" "${iostat_pid}" "${wchan_pid}" \
               "${ycsb_pid}" "${gate_pid}"; do
    if [[ -n ${child} ]]; then
      kill -TERM "${child}" 2>/dev/null || true
    fi
  done
}

interrupted()
{
  stop_children
  exit 130
}

trap interrupted INT TERM

find_target_ycsb()
{
  local comm_file pid command_line

  for comm_file in /proc/[0-9]*/comm; do
    [[ -r ${comm_file} ]] || continue
    if [[ $(<"${comm_file}") != ycsb ]]; then
      continue
    fi

    pid=${comm_file#/proc/}
    pid=${pid%/comm}
    [[ -r /proc/${pid}/cmdline ]] || continue
    command_line=$(tr '\0' ' ' < "/proc/${pid}/cmdline")
    if [[ ${command_line} == *"axiom.dbpath=${target}"* ]]; then
      printf '%s\n' "${pid}"
      return 0
    fi
  done

  return 1
}

printf 'tag=%s\nresults=%s\ntarget=%s\n' "${tag}" "${out}" "${target}"
printf 'profile_start_ops=%s\nprofile_seconds=%s\nprofile_device=%s\n\n' \
  "${profile_start_ops}" "${profile_seconds}" "${profile_device:-unknown}"

AXIOM_MEMTABLE_SHARDS=32 \
AXIOM_ADAPTIVE_MEMTABLE_SHARDS="${adaptive_shards}" \
AXIOM_MEMTABLE_SET_BYTES=382730240 \
AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES=637534208 \
AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS=4 \
AXIOM_DELAYED_WRITE_BYTES_PER_SEC=0 \
AXIOM_FLUSH_BACKLOG_SLOWDOWN_SETS=2 \
AXIOM_FLUSH_BACKLOG_STOP_SETS=4 \
AXIOM_FLUSH_SORT_THREADS=0 \
AXIOM_PACE_COMPENSATE=1 \
AXIOM_FUSED_L0_PROMOTION="${fused_l0}" \
AXIOM_COALESCED_L0_FLUSH="${coalesced_l0}" \
  bench/run_axiom_load_gate.sh \
    "${target}" "${record_count}" "${out}" "${threads}" &
gate_pid=$!

for _ in $(seq 1 500); do
  ycsb_pid=$(find_target_ycsb || true)
  [[ -n ${ycsb_pid} ]] && break
  kill -0 "${gate_pid}" 2>/dev/null || break
  sleep 0.02
done

if [[ -z ${ycsb_pid} ]]; then
  printf 'ERROR: could not locate the YCSB process for %s\n' "${target}" >&2
  wait "${gate_pid}"
  exit $?
fi

printf 'gate_pid=%s\nycsb_pid=%s\n' "${gate_pid}" "${ycsb_pid}" |
  tee "${out}/profile.meta"

observed=0
while kill -0 "${gate_pid}" 2>/dev/null; do
  observed=$(awk '
    / sec: [0-9]+ operations;/ {
      value=$5
    }
    END {
      gsub(/[^0-9]/, "", value)
      print value + 0
    }
  ' "${load_log}" 2>/dev/null)

  if (( observed >= profile_start_ops )); then
    break
  fi
  sleep 1
done

if ! kill -0 "${ycsb_pid}" 2>/dev/null; then
  printf 'ERROR: YCSB exited before profiling began\n' >&2
  wait "${gate_pid}"
  exit $?
fi

printf '\n=== PROFILE START operations=%s ===\n' "${observed}"

pidstat -h -u -r -d -w -t -p "${ycsb_pid}" 1 "${profile_seconds}" \
  > "${out}/pidstat.txt" 2>&1 &
pidstat_pid=$!

iostat -y -x -d -m 1 "${profile_seconds}" \
  > "${out}/iostat.txt" 2>&1 &
iostat_pid=$!

(
  end=$((SECONDS + profile_seconds))
  while (( SECONDS < end )) && kill -0 "${ycsb_pid}" 2>/dev/null; do
    printf 'sample_seconds=%s\n' "${SECONDS}"
    ps -L -p "${ycsb_pid}" \
      -o tid=,pcpu=,stat=,wchan:36=,comm= 2>/dev/null
    sleep 0.25
  done
) > "${out}/wchan.raw" &
wchan_pid=$!

perf_rc=0
"${perf_command[@]}" record \
  -F 199 \
  -e cpu-clock \
  --call-graph fp \
  -p "${ycsb_pid}" \
  -o "${perf_data}" \
  -- sleep "${profile_seconds}" \
  > "${out}/perf-record.txt" 2>&1 || perf_rc=$?

wait "${pidstat_pid}" 2>/dev/null || true
wait "${iostat_pid}" 2>/dev/null || true
wait "${wchan_pid}" 2>/dev/null || true
pidstat_pid=
iostat_pid=
wchan_pid=

wait "${gate_pid}"
gate_rc=$?
gate_pid=

if (( perf_uses_sudo == 1 )); then
  sudo -n chown "$(id -u):$(id -g)" "${perf_data}" 2>/dev/null || true
fi

if (( perf_rc == 0 )) && [[ -s ${perf_data} ]]; then
  "${perf_command[@]}" report \
    -f \
    -i "${perf_data}" \
    --stdio \
    --no-children \
    -g none \
    --sort comm,dso,symbol \
    --percent-limit 0.25 \
    > "${out}/oncpu.txt" 2>&1
fi

awk '
  /^sample_seconds=/ {
    sample=$0
    next
  }
  NF >= 5 {
    count[$4 " " $5]++
    total++
  }
  END {
    for (key in count) {
      printf "%10d %6.2f%% %s\n", count[key], 100 * count[key] / total, key
    }
  }
' "${out}/wchan.raw" | sort -nr > "${out}/wchan-counts.txt"

printf '\n=== LOAD RESULT ===\n'
grep -E \
  '^(state|gate_failures|foreground_seconds|cleanup_seconds|settled_throughput_ops_s)=' \
  "${status_file}" 2>/dev/null || true

grep -F \
  -e '[axiom-write-stalls]' \
  -e '[axiom-cpu-foreground]' \
  -e '[axiom-memory]' \
  "${load_log}" 2>/dev/null || true

printf '\n=== PROCESS RESOURCES ===\n'
grep -F \
  -e 'User time (seconds)' \
  -e 'System time (seconds)' \
  -e 'Percent of CPU this job got' \
  -e 'Maximum resident set size' \
  -e 'Major (requiring I/O) page faults' \
  -e 'Minor (reclaiming a frame) page faults' \
  -e 'Voluntary context switches' \
  -e 'Involuntary context switches' \
  "${out}/load-${record_count}.time" 2>/dev/null || true

printf '\n=== WAIT CHANNELS ===\n'
sed -n '1,40p' "${out}/wchan-counts.txt" 2>/dev/null

printf '\n=== PROFILE DEVICE DURING PROFILE ===\n'
awk -v device="${profile_device}" '
  $1 == device && NF >= 23 {
    samples++
    read_mb += $3
    write_mb += $9
    queue += $22
    util += $23
    if ($3 > max_read_mb) max_read_mb=$3
    if ($9 > max_write_mb) max_write_mb=$9
    if ($22 > max_queue) max_queue=$22
    if ($23 > max_util) max_util=$23
  }
  END {
    if (samples > 0) {
      printf "samples=%d avg_read_MB_s=%.2f max_read_MB_s=%.2f " \
             "avg_write_MB_s=%.2f max_write_MB_s=%.2f " \
             "avg_queue=%.2f max_queue=%.2f avg_util=%.2f%% max_util=%.2f%%\n", \
             samples, read_mb / samples, max_read_mb,
             write_mb / samples, max_write_mb,
             queue / samples, max_queue, util / samples, max_util
    }
  }
' "${out}/iostat.txt" 2>/dev/null

printf '\n=== ON-CPU SELF PROFILE ===\n'
awk '
  /^[[:space:]]+[0-9]+\.[0-9]+%/ {
    line=$0
    gsub(/[[:space:]]+/, " ", line)
    sub(/^ /, "", line)
    print substr(line, 1, 220)
    shown++
    if (shown == 80) exit
  }
' "${out}/oncpu.txt" 2>/dev/null

printf '\n=== PROFILE FILES ===\n'
ls -lh \
  "${out}/oncpu.data" \
  "${out}/oncpu.txt" \
  "${out}/pidstat.txt" \
  "${out}/iostat.txt" \
  "${out}/wchan-counts.txt" 2>/dev/null || true

printf '\nperf_exit=%s\nload_exit=%s\ntag=%s\nresults=%s\n' \
  "${perf_rc}" "${gate_rc}" "${tag}" "${out}"

if (( gate_rc != 0 || perf_rc != 0 )); then
  exit 1
fi
