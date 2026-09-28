#!/usr/bin/env python3
"""Finalize one known completed campaign; do not launch, stop, or edit a run.

The original Splinter manifest remains unchanged (and its status-file check
continues to fail). Accept only the pinned, proven duplicate ExecStopPost append;
all other original artifacts must still pass their original checksums.
"""
import datetime
import hashlib
import json
import pathlib
import subprocess
import sys

ROOT = pathlib.Path('/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q')
ARM = ROOT / 'runs/splinter-pycz0c0q'
MANIFEST_SHA = '3bc3f89106042e6d99fdc2904c66bdfc92cafd4ef24adf4209f3b1587cdb6b9f'
STATUS_SHA = '6fea7c8e515053c49d4a189b821d4bf135889eae664c228549fedee546fd4f88'
PREFIX_SHA = '005192d33cf48a22471f6a4389e8d58c99ca18b1776cc5f229f01a8126712ac9'
SUFFIX = b'permission_restore=PASS\npermission_restore_utc=2026-09-25T12:37:35Z\n'


def require(ok, why):
    if not ok:
        raise ValueError(why)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def prove_duplicate(status, manifest):
    require(digest(manifest) == MANIFEST_SHA, 'original manifest changed')
    require(digest(status) == STATUS_SHA, 'observed status changed')
    require(status.endswith(SUFFIX), 'unexpected appended bytes')
    prefix = status[:-len(SUFFIX)]
    require(digest(prefix) == PREFIX_SHA, 'original status prefix mismatch')
    require(prefix.count(SUFFIX) == 1, 'append was not one exact duplicate')
    require(prefix.endswith(b'validation=PASS\nstate=EXITED\nexit=0\n'
                            b'finished_utc=2026-09-25T12:37:35Z\n'), 'original terminal state')
    return prefix


def run(*args, cwd=None):
    return subprocess.run(list(map(str, args)), cwd=cwd, check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout


def create(path, data):
    with path.open('xb') as out:
        out.write(data)


def main():
    # Only frozen, originally hashed reporting/validation helpers are used.
    run('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=ROOT)
    sys.path.insert(0, str(ROOT))
    import transition_campaign as campaign
    import report_phases

    halted = (ROOT / 'status.json').read_bytes()
    require(json.loads(halted)['state'] == 'HALTED', 'not the known stopped coordinator')
    require(not (ROOT / 'completion-finalization.json').exists(), 'already finalized')
    for name in ('RESULTS.md', 'comparison.json'):
        require(not (ROOT / name).exists(), 'existing comparison')
    for name in ('RESULTS.md', 'transition-analysis.json', 'intervals.jsonl', 'analysis-results.sha256'):
        require(not (ARM / name).exists(), 'existing Splinter derived output')

    status = (ARM / 'tracked-service.status').read_bytes()
    manifest = (ARM / 'completed-results.sha256').read_bytes()
    prefix = prove_duplicate(status, manifest)
    checked = []
    for line in manifest.decode().splitlines():
        expected, name = line.split('  ', 1)
        actual = digest(prefix if name == 'tracked-service.status' else (ARM / name).read_bytes())
        require(actual == expected, 'original artifact mismatch: ' + name)
        checked.append(name)
    require(checked.count('tracked-service.status') == 1, 'status manifest membership')
    for name in ('input.sha256', 'manifest.sha256', 'predecessor.sha256', 'qualification.sha256'):
        run('sha256sum', '--check', '--quiet', name, cwd=ARM)

    s = campaign.check_phase_predecessor.fields(ARM / 'tracked-service.status')
    require(s['state'] == 'EXITED' and s['exit'] == '0' and s['validation'] == 'PASS'
            and s['permission_restore'] == 'PASS', 'Splinter terminal fields')
    require(s['service_pid'] == '3869623' and s['service_start_ticks'] == '74752233'
            and s['ycsb_pid'] == '3869742' and s['ycsb_start_ticks'] == '74758744'
            and s['wrapper_pid'] == '3869739', 'run identity changed')
    for pid in (s['service_pid'], s['ycsb_pid'], s['wrapper_pid'], '3560768'):
        require(not pathlib.Path('/proc', pid).exists(), 'original process still present')
    for unit in (s['unit'], 'axiom-ycsb-eval-static-phases-pycz0c0q.service'):
        require(run('systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value').strip() == '0', 'active main PID')
        require(run('systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value').strip() == 'inactive', 'active unit')
    require(run('stat', '-c', '%U:%G %a', '/dev/nvme2n1').strip() == 'root:disk 660', 'raw permissions')
    validated = json.loads(run(sys.executable, '-B', ARM / 'validate_phases.py', ARM,
        '--engine', 'splinter', '--records', '5000000000', '--clients', '96',
        '--schedule', 'C:300000,A:300000,E:300000,M1:300000,C:300000'))
    require(validated == json.loads((ARM / 'summary.json').read_text()), 'repeat validation differs')

    reports = []
    for name in campaign.ORDER[:-1]:
        path = ROOT / 'runs' / (name + '-pycz0c0q')
        campaign.completed(path)
        run('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=path)
        reports.append(json.loads((path / 'transition-analysis.json').read_text()))

    # Preserve both the failure and the exact observed append. Never truncate
    # tracked-service.status or replace completed-results.sha256 to make it pass.
    create(ROOT / 'status.before-finalization.json', halted)
    create(ARM / 'status.at-original-hash.txt', prefix)
    journal = run('journalctl', '--user', '-u', s['unit'], '-u',
                  'axiom-ycsb-eval-static-phases-pycz0c0q.service', '--since',
                  '2026-09-25 12:36:00 UTC', '--until', '2026-09-25 12:39:00 UTC', '--no-pager')
    create(ROOT / 'finalization-journal.txt', journal.encode())
    receipt = dict(utc=campaign.utc(), state='VERIFIED_EXACT_DUPLICATE_STATUS_APPEND',
        native_validation='PASS', original_manifest_sha256=MANIFEST_SHA,
        original_status_sha256=PREFIX_SHA, observed_status_sha256=STATUS_SHA,
        appended_bytes=SUFFIX.decode(), unmodified_original_artifacts=checked,
        cause='normal restore then ExecStopPost restore appended the same two lines after hashing',
        original_manifest_still_fails_for_status=True, benchmark_rerun=False,
        benchmark_stop=False, measurements_modified=False, parent_evaluation_complete=False)
    create(ROOT / 'completion-finalization.json', (json.dumps(receipt, indent=2) + '\n').encode())
    reports.append(report_phases.report(ARM, 'splinter'))
    report_phases.comparison(ROOT, reports)
    with (ROOT / 'RESULTS.md').open('a') as out:
        out.write('\nArtifact incident: Splinter\'s exit hook appended two duplicate permission-restoration '
                  'lines after the status checksum was frozen. The original status prefix exactly '
                  'matches its original hash; every measurement file passes unchanged. The native '
                  'validator was rerun and exactly reproduces summary.json. Original artifacts and '
                  'the HALTED coordinator state are preserved. See completion-finalization.json, '
                  'status.before-finalization.json and finalization-journal.txt. The original '
                  'manifest still reports the documented status-only mismatch. No benchmark rerun.\n')
    paths = [ROOT / name for name in ('RESULTS.md', 'comparison.json',
             'completion-finalization.json', 'status.before-finalization.json', 'finalization-journal.txt')]
    paths += [ARM / name for name in ('status.at-original-hash.txt', 'tracked-service.status',
                                    'completed-results.sha256')]
    campaign.freeze(ROOT, 'finalization-results.sha256', paths + [pathlib.Path(__file__).resolve()])
    run('sha256sum', '--check', '--quiet', 'finalization-results.sha256', cwd=ROOT)
    campaign.publish(ROOT, 'TRANSITIONS_COMPLETE', results=str(ROOT / 'RESULTS.md'),
        finalization_receipt=str(ROOT / 'completion-finalization.json'),
        requested_initial_sequence_complete=True,
        remaining='longer/burst/moving-locality schedules and broader evaluation plan')
    print((ROOT / 'RESULTS.md').read_text())


if __name__ == '__main__':
    main()
