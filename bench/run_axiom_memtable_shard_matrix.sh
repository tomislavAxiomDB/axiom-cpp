#!/usr/bin/env bash
# Controlled AWS A/B for the over-sharding seen in the 2026-08-19 profile.
# Four ordinary foreground loads (ABBA order) distinguish the shard effect
# from time/order drift without changing the aggregate memtable memory budget.
set -o pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "${repo_root}" || exit 1

record_count=${1:-100000000}
threads=${2:-16}
suite=${3:-"aws-axiom-shards16-abba-$(date -u +%Y%m%dT%H%M%SZ)-$$"}

if [[ ! ${record_count} =~ ^[1-9][0-9]*$ ]] ||
   [[ ! ${threads} =~ ^[1-9][0-9]*$ ]] ||
   [[ ! ${suite} =~ ^[A-Za-z0-9._-]+$ ]]; then
  printf 'usage: %s [RECORD_COUNT] [THREADS] [SUITE]\n' "$0" >&2
  exit 2
fi

if [[ ! -d third_party/YCSB-cpp/build-axiom ]]; then
  printf '%s\n' 'missing Axiom YCSB build directory' >&2
  exit 2
fi
cmake --build third_party/YCSB-cpp/build-axiom -j"$(nproc)" || exit $?

suite_out="bench/results/${suite}"
mkdir -p "${suite_out}"
summary="${suite_out}/summary.tsv"

if [[ ! -e ${summary} ]]; then
  printf 'order\tarm\tshards\tstate\tforeground_sec\tcleanup_sec\tsettled_ops_sec\tsystem_sec\tcpu\trss_kib\tset_wait_sec\trotation_sec\treservation_wait_sec\ttag\ttarget\n' \
    > "${summary}"
fi

arms=(shards32_a shards16_a shards16_b shards32_b)
shards=(32 16 16 32)

for i in "${!arms[@]}"; do
  arm=${arms[$i]}
  shard_count=${shards[$i]}
  tag="${suite}-${arm}"
  out="bench/results/${tag}"
  target="/mnt/nvme1/axiom-runs/${tag}"
  status="${out}/load-${record_count}.status"
  log="${out}/load-${record_count}.log"
  time_file="${out}/load-${record_count}.time"

  if [[ -f ${status} ]] && grep -Fqx 'state=COMPLETE' "${status}"; then
    printf '\n=== SKIP arm=%s (already complete) ===\n' "${arm}"
  else
    if [[ -e ${out} || -e ${target} ]]; then
      printf 'refusing partial/non-fresh arm: %s or %s\n' "${out}" "${target}" >&2
      exit 2
    fi

    printf '\n=== START order=%s arm=%s shards=%s ===\n' \
      "$((i + 1))" "${arm}" "${shard_count}"

    AXIOM_MEMTABLE_SHARDS="${shard_count}" \
    AXIOM_ADAPTIVE_MEMTABLE_SHARDS=false \
    AXIOM_MEMTABLE_SET_BYTES=382730240 \
    AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES=637534208 \
    AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS=4 \
    AXIOM_DELAYED_WRITE_BYTES_PER_SEC=0 \
    AXIOM_FLUSH_BACKLOG_SLOWDOWN_SETS=2 \
    AXIOM_FLUSH_BACKLOG_STOP_SETS=4 \
    AXIOM_FLUSH_SORT_THREADS=0 \
    AXIOM_PACE_COMPENSATE=1 \
      bench/run_axiom_load_gate.sh \
        "${target}" "${record_count}" "${out}" "${threads}" || exit $?
  fi

  state=$(awk -F= '$1 == "state" {print $2}' "${status}")
  foreground=$(awk -F= '$1 == "foreground_seconds" {print $2}' "${status}")
  cleanup=$(awk -F= '$1 == "cleanup_seconds" {print $2}' "${status}")
  settled=$(awk -F= '$1 == "settled_throughput_ops_s" {print $2}' "${status}")
  system_sec=$(awk -F: '/System time \(seconds\)/ {gsub(/^[[:space:]]+/, "", $2); print $2}' "${time_file}")
  cpu=$(awk -F: '/Percent of CPU/ {gsub(/^[[:space:]]+/, "", $2); print $2}' "${time_file}")
  rss=$(awk -F: '/Maximum resident set size/ {gsub(/^[[:space:]]+/, "", $2); print $2}' "${time_file}")

  stall_line=$(grep -F '[axiom-write-stalls]' "${log}" | tail -1)
  memory_line=$(grep -F '[axiom-memory]' "${log}" | tail -1)
  set_ns=$(awk '{for(i=1;i<=NF;i++) if($i ~ /^set_ns=/){sub(/^set_ns=/,"",$i); print $i}}' <<< "${stall_line}")
  rot_ns=$(awk '{for(i=1;i<=NF;i++) if($i ~ /^rot_ns=/){sub(/^rot_ns=/,"",$i); print $i}}' <<< "${stall_line}")
  reservation_ns=$(awk '{for(i=1;i<=NF;i++) if($i ~ /^reservation_wait_ns=/){sub(/^reservation_wait_ns=/,"",$i); print $i}}' <<< "${memory_line}")
  set_sec=$(awk -v ns="${set_ns:-0}" 'BEGIN {printf "%.6f", ns / 1e9}')
  rot_sec=$(awk -v ns="${rot_ns:-0}" 'BEGIN {printf "%.6f", ns / 1e9}')
  reservation_sec=$(awk -v ns="${reservation_ns:-0}" 'BEGIN {printf "%.6f", ns / 1e9}')

  awk -F '\t' -v arm="${arm}" 'NR > 1 && $2 == arm {found=1} END {exit found ? 0 : 1}' \
    "${summary}" ||
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$((i + 1))" "${arm}" "${shard_count}" "${state}" \
      "${foreground}" "${cleanup}" "${settled}" "${system_sec}" \
      "${cpu}" "${rss}" "${set_sec}" "${rot_sec}" \
      "${reservation_sec}" "${tag}" "${target}" >> "${summary}"
done

printf '\n=== RESULTS suite=%s ===\n' "${suite}"
if command -v column >/dev/null 2>&1; then
  column -t -s $'\t' "${summary}"
else
  cat "${summary}"
fi

awk -F '\t' '
  NR == 1 {next}
  $4 == "COMPLETE" {
    n[$3]++
    settled[$3]+=$7
    system[$3]+=$8
    rss[$3]+=$10
    setwait[$3]+=$11
    rotation[$3]+=$12
    reservation[$3]+=$13
  }
  END {
    if (n[16] == 0 || n[32] == 0) exit
    s16=settled[16]/n[16]; s32=settled[32]/n[32]
    y16=system[16]/n[16]; y32=system[32]/n[32]
    r16=rss[16]/n[16]; r32=rss[32]/n[32]
    w16=setwait[16]/n[16]; w32=setwait[32]/n[32]
    o16=rotation[16]/n[16]; o32=rotation[32]/n[32]
    m16=reservation[16]/n[16]; m32=reservation[32]/n[32]
    printf "\nmean 16-shard deltas versus 32 shards\n"
    printf "  settled throughput  %.2f -> %.2f  %+.2f%%\n", s32,s16,100*(s16/s32-1)
    printf "  system CPU seconds  %.2f -> %.2f  %+.2f%%\n", y32,y16,100*(y16/y32-1)
    printf "  maximum RSS KiB     %.0f -> %.0f  %+.2f%%\n", r32,r16,100*(r16/r32-1)
    printf "  set-mutex wait sec  %.3f -> %.3f", w32,w16
    if (w32 > 0) printf "  %+.2f%%", 100*(w16/w32-1)
    printf "\n"
    printf "  rotation sec        %.3f -> %.3f", o32,o16
    if (o32 > 0) printf "  %+.2f%%", 100*(o16/o32-1)
    printf "\n"
    printf "  reservation wait    %.3f -> %.3f", m32,m16
    if (m32 > 0) printf "  %+.2f%%", 100*(m16/m32-1)
    printf "\n"
  }
' "${summary}"

printf '\nsuite=%s\nresults=%s\n' "${suite}" "${suite_out}"
