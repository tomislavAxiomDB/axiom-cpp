#!/usr/bin/env python3
"""Corrected fold-policy validation for runs that failed ONLY the frozen retry rule.

Never edits a result directory: original status, manifests, service exit 1 and
validation=FAIL stay as recorded. Writes a separate attestation per run here.
Requires: native exit 0, summary PASS, intact manifests, the exact frozen-checker
failure as the only postprocessing failure, corrected checker PASS with the
intervening allocation attributed to another completed merge, and the checks the
runner skipped (workspace, cache mode, policy config lines) passing with the
run's own frozen tools.
"""
import hashlib
import json
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify_fold_policy import analyze  # noqa: E402

RUNS = {
    'h7pi3mmj': '/home/ubuntu/axiom-release-run.20260930.h7pi3mmj/growth.growth-h7pi3mmj/runs/axiom-on-growth-h7pi3mmj',
    'pkljpskx': '/home/ubuntu/axiom-l0fix-run.20261001.pkljpskx/growth.growth-pkljpskx/runs/axiom-on-growth-pkljpskx',
}
FROZEN_ERROR = 'ValueError: changed claim or retry after output allocation'
CONFIG_LINES = (
    r'\[config\] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages',
    r'\[config\] rolling_relative_sizing=1 reference=largest_next_tier_run .*optional_growth_bound='
    r'fanout_or_full_feeder growth_scope=all_disk_tiers',
    r'optional_pressure=foreground_scan_get_write optional_io=isolated_ranges_and_mixed_byte_rate '
    r'optional_runtime_cost=direct_foreground same_tier_scans=complete_substantial_cohort',
    r'(?m)^\[config\] optional_compaction_mode=paced$',
)


def require(ok, why):
    if not ok:
        raise SystemExit('REFUSED: ' + why)


def sha(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def fields(path):
    out = {}
    for line in pathlib.Path(path).read_text().splitlines():
        if '=' in line:
            key, value = line.split('=', 1)
            out[key] = value  # the trap's trailing state=FAILED wins, as recorded
    return out


def run(*argv, cwd=None):
    return subprocess.run(list(map(str, argv)), cwd=cwd, text=True, capture_output=True)


def revalidate(name, directory):
    d = pathlib.Path(directory)
    s = fields(d/'tracked-service.status')
    require(s.get('result_dir') == str(d) and s.get('exit') == '1' and s.get('validation') == 'FAIL'
            and s.get('state') == 'FAILED' and s.get('permission_restore') == 'PASS',
            name + ': not the expected completed postprocessing failure')
    unit = s['unit']
    show = run('systemctl', '--user', 'show', unit, '-p', 'MainPID', '-p', 'ActiveState').stdout
    require('MainPID=0' in show and 'ActiveState=inactive' in show, name + ': unit active')
    for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        require(s.get(key, '').isdigit() and not pathlib.Path('/proc', s[key]).exists(),
                name + ': process present')
    for manifest in ('input.sha256', 'manifest.sha256'):
        require(run('sha256sum', '--check', '--quiet', manifest, cwd=d).returncode == 0,
                name + ': ' + manifest)
    # The runner's trap appends state=FAILED after completed-results.sha256 was written.
    lines = [l for l in (d/'completed-results.sha256').read_text().splitlines()
             if not l.endswith('  tracked-service.status')]
    check = subprocess.run(['sha256sum', '--check', '--quiet', '-'], input='\n'.join(lines)+'\n',
                           text=True, cwd=d, capture_output=True)
    require(lines and check.returncode == 0, name + ': completed results changed')
    require(re.findall(r'^\s*Exit status: (\d+)\s*$', (d/'time.log').read_text(), re.M) == ['0'],
            name + ': native process did not succeed')
    summary = json.loads((d/'summary.json').read_text())
    require(summary['validation'] == 'PASS', name + ': benchmark validation did not pass')
    old = run(sys.executable, '-B', d/'verify_fold_policy.py', d/'run.log')
    require(old.returncode == 1 and old.stderr.rstrip().endswith(FROZEN_ERROR),
            name + ': different frozen-checker failure')
    service = (d/'service.log').read_text()
    require(service.count('Traceback (most recent call last):') == 1 and service.count(FROZEN_ERROR) == 1,
            name + ': additional postprocessing failure')
    log = (d/'run.log').read_text()
    policy = analyze(log)
    attributed = [a for f in policy['completed_folds'] for a in f['other_merge_allocations']]
    require(policy['committed'] > 0 and attributed, name + ': not the diagnosed attribution case')
    workspace = run(sys.executable, '-B', d/'verify_workspace.py', d/'run.log')
    sharing = fields(d/'run-identity.env')['sharing']
    cache = run(sys.executable, '-B', d/'verify_cache_mode.py', d, sharing)
    require(workspace.returncode == 0 and json.loads(workspace.stdout)['validation'] == 'PASS',
            name + ': workspace check')
    require(cache.returncode == 0 and json.loads(cache.stdout)['validation'] == 'PASS',
            name + ': cache-mode check')
    for pattern in CONFIG_LINES:
        require(re.search(pattern, log), name + ': missing config ' + pattern)
    return dict(validation='PASS', run=name, result=str(d), unit=unit, native_exit=0,
                original_service_exit=1, original_validation='FAIL', original_state=s['state'],
                original_checker_sha256=sha(d/'verify_fold_policy.py'), original_checker_error=FROZEN_ERROR,
                corrected_checker_sha256=sha(HERE/'verify_fold_policy.py'), corrected_policy=policy,
                flush_workspace=json.loads(workspace.stdout), shared_cache=json.loads(cache.stdout),
                summary_sha256=sha(d/'summary.json'),
                completed_results_sha256=sha(d/'completed-results.sha256'),
                result_directory_modified=False)


if __name__ == '__main__':
    names = sys.argv[1:] or list(RUNS)
    for name in names:
        proof = revalidate(name, RUNS[name])
        out = HERE/('corrected-validation-'+name+'.json')
        with out.open('x') as f:
            f.write(json.dumps(proof, indent=2) + '\n')
        print(name, proof['validation'], out)
