#!/usr/bin/env bash
# One GitHub Actions job on a self-hosted runner: one tier of ci/run_suite.py.
#
# usage: ci/github_job.sh release|sanitizer|portable|tsan
#
# Runner environment (put these in the runner's .env file, see ci/README.md):
#   AXIOM_CI_WORK             directory for the build and the results (default $RUNNER_TEMP, which the
#                             runner empties after each job). A release build takes ~8 GB.
#   AXIOM_CI_CMAKE_ARGS_FILE  this machine's extra configure arguments (libpq paths, FetchContent mirrors)
#
# On a machine that has the benchmark lock (/mnt/nvme1/.axiom-benchmark.lock) the job holds that lock for its
# whole run and fails at once if a benchmark or another job holds it.
#
# Results go to $AXIOM_CI_OUT (exported to later steps): status.json, junit.xml and one log per step. The
# build directory is removed afterwards; the results are kept.
set -uo pipefail

mode="${1:-}"
case "$mode" in
    release|sanitizer|portable|tsan) ;;
    *) echo "usage: $0 release|sanitizer|portable|tsan" >&2; exit 2 ;;
esac

source_dir="$(cd "$(dirname "$0")/.." && pwd)"
work="${AXIOM_CI_WORK:-${RUNNER_TEMP:-}}"
if [ -z "$work" ]; then
    echo "set AXIOM_CI_WORK (or run under a GitHub runner, which sets RUNNER_TEMP)" >&2
    exit 2
fi
out="$work/run-${GITHUB_RUN_ID:-local}-${GITHUB_RUN_ATTEMPT:-1}-$mode"
if [ -n "${GITHUB_ENV:-}" ]; then
    echo "AXIOM_CI_OUT=$out" >> "$GITHUB_ENV"
fi

args=(--mode "$mode" --out "$out" --source "$source_dir")
lock=/mnt/nvme1/.axiom-benchmark.lock
if [ -e "$lock" ]; then
    args+=(--lock "$lock")
fi
if [ -n "${AXIOM_CI_CMAKE_ARGS_FILE:-}" ]; then
    args+=(--cmake-args-file "$AXIOM_CI_CMAKE_ARGS_FILE")
fi

python3 "$source_dir/ci/run_suite.py" "${args[@]}"
rc=$?

if [ -n "${GITHUB_STEP_SUMMARY:-}" ] && [ -f "$out/status.json" ]; then
    python3 -I - "$out/status.json" >> "$GITHUB_STEP_SUMMARY" <<'EOF'
import datetime, json, sys
s = json.load(open(sys.argv[1]))
def seconds(step):
    if 'end' not in step:
        return 'did not finish'
    t = lambda k: datetime.datetime.fromisoformat(step[k])
    return f"{(t('end') - t('start')).total_seconds():.0f} s"
print(f"### {s.get('mode')} tier: {s.get('state')}\n")
print(f"Commit `{s.get('commit', '?')}`, {s.get('tests_selected', '?')} tests selected "
      f"(never run: `{s.get('never_run')}`).\n")
print('| Step | Time | Exit |\n|---|---|---|')
for step in s.get('steps', []):
    print(f"| {step['name']} | {seconds(step)} | {step.get('returncode', '-')} |")
failed = s.get('failed') or []
print(f"\nFailed tests: {len(failed)}")
for name in failed:
    alone = s.get('alone', {}).get(name)
    note = '' if alone is None else (' (passed when rerun alone)' if alone == 0 else ' (also failed alone)')
    print(f"- `{name}`{note}")
if s.get('error'):
    print(f"\nError: `{s['error']}`")
EOF
fi

# The build is temporary; status.json, junit.xml and the logs stay in $out.
rm -rf -- "$out/build"
exit "$rc"
