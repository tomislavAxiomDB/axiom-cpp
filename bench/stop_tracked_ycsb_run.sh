#!/usr/bin/env bash
set -euo pipefail

usage() {
  printf 'usage: %s STATUS_FILE EXPECTED_UNIT EXPECTED_MAIN_PID STOP_REQUEST_UTC\n' "$0" >&2
  exit 2
}

[[ $# == 4 ]] || usage

status_file=$1
expected_unit=$2
expected_main_pid=$3
stop_request_utc=$4

case ${expected_unit} in
  axiom-leanstore-ae-diagnostic-20261024.service) ;;
  axiom-scan-budget5b-1x-rolling-v1-20261109.service) ;;
  axiom-ycsb-postload-*.service|axiom-ycsb-range-e-*.service|axiom-ycsb-native-calibration-*.service|axiom-ycsb-eval-static-*.service|axiom-ycsb-eval-splinter-mixed-*.service|axiom-ycsb-eval-rocks-mixed-*.service|axiom-ycsb-eval-graph-*.service|axiom-ycsb-eval-relational-*.service|axiom-ycsb-eval-snapshot-*.service|axiom-series[0-9]*-*.service) ;;
  *) printf 'refusing unexpected unit: %s\n' "${expected_unit}" >&2; exit 2 ;;
esac
case ${expected_main_pid} in
  ''|*[!0-9]*) printf 'invalid expected main PID: %s\n' "${expected_main_pid}" >&2; exit 2 ;;
esac
[[ ${stop_request_utc} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] || {
  printf 'invalid stop-request timestamp: %s\n' "${stop_request_utc}" >&2
  exit 2
}
[[ -f ${status_file} ]] || {
  printf 'tracked status does not exist: %s\n' "${status_file}" >&2
  exit 2
}

status_unit=$(awk -F= '$1 == "unit" { print $2; exit }' "${status_file}")
status_pid=$(awk -F= '$1 == "service_pid" { print $2; exit }' "${status_file}")
status_state=$(awk -F= '$1 == "state" { state=$2 } END { print state }' "${status_file}")
status_started_utc=$(awk -F= '$1 == "started_utc" { print $2; exit }' "${status_file}")
status_result=$(awk -F= '$1 == "result_dir" { print substr($0, index($0, "=") + 1); exit }' \
  "${status_file}")
manager_scope=$(awk -F= '$1 == "service_scope" { print $2; exit }' "${status_file}")
case ${manager_scope:-user} in
  user) inspect_service=(systemctl --user); stop_service=(systemctl --user) ;;
  system)
    case ${expected_unit} in
      axiom-ycsb-native-calibration-*.service|axiom-ycsb-postload-native-*.service) ;;
      *) printf 'system scope is not permitted for this unit\n' >&2; exit 2 ;;
    esac
    inspect_service=(systemctl); stop_service=(sudo -n systemctl) ;;
  *) printf 'invalid tracked service scope\n' >&2; exit 2 ;;
esac

[[ ${status_unit} == "${expected_unit}" ]] || {
  printf 'unit identity mismatch: expected=%s status=%s\n' \
    "${expected_unit}" "${status_unit:-missing}" >&2
  exit 2
}
[[ ${status_pid} == "${expected_main_pid}" ]] || {
  printf 'PID identity mismatch: expected=%s status=%s\n' \
    "${expected_main_pid}" "${status_pid:-missing}" >&2
  exit 2
}
[[ ${status_state} == RUNNING ]] || {
  printf 'tracked run is not RUNNING: state=%s result_dir=%s\n' \
    "${status_state:-missing}" "${status_result:-missing}" >&2
  exit 2
}
[[ ${status_started_utc} =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?(Z|\+00:00)$ ]] || {
  printf 'tracked status has no valid start timestamp: %s\n' \
    "${status_started_utc:-missing}" >&2
  exit 2
}
started_epoch=$(date -u -d "${status_started_utc}" +%s.%N)
request_epoch=$(date -u -d "${stop_request_utc}" +%s.%N)
[[ ${started_epoch} < ${request_epoch} || ${started_epoch} == "${request_epoch}" ]] || {
  printf 'refusing replacement launched after stop request: started=%s request=%s unit=%s\n' \
    "${status_started_utc}" "${stop_request_utc}" "${expected_unit}" >&2
  exit 2
}

active_state=$("${inspect_service[@]}" show "${expected_unit}" -p ActiveState --value)
main_pid=$("${inspect_service[@]}" show "${expected_unit}" -p MainPID --value)
[[ ${active_state} == active ]] || {
  printf 'tracked unit is not active: unit=%s state=%s\n' \
    "${expected_unit}" "${active_state:-missing}" >&2
  exit 2
}
[[ ${main_pid} == "${expected_main_pid}" ]] || {
  printf 'live PID identity mismatch: expected=%s actual=%s\n' \
    "${expected_main_pid}" "${main_pid:-missing}" >&2
  exit 2
}

printf 'stopping exact tracked run: unit=%s pid=%s result_dir=%s\n' \
  "${expected_unit}" "${expected_main_pid}" "${status_result}"
"${stop_service[@]}" stop "${expected_unit}"

active_state=$("${inspect_service[@]}" show "${expected_unit}" -p ActiveState --value)
main_pid=$("${inspect_service[@]}" show "${expected_unit}" -p MainPID --value)
# A runner that records an interruption and exits nonzero leaves systemd in
# failed, even after the cgroup has stopped. Preserve that failure state.
[[ ( ${active_state} == inactive || ${active_state} == failed ) && ${main_pid} == 0 ]] || {
  printf 'tracked unit did not stop: unit=%s state=%s pid=%s\n' \
    "${expected_unit}" "${active_state}" "${main_pid}" >&2
  exit 1
}
