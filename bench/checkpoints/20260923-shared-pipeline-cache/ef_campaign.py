#!/usr/bin/env python3
"""Authorized E200M/F1B continuation of the completed idle-release 5B sweep."""
import argparse
import datetime
import json
import os
import pathlib
import shutil
import subprocess
import tempfile

import idle_campaign as base

HERE = pathlib.Path(__file__).resolve().parent
INITIAL = pathlib.Path('/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/runs/D')
INITIAL_UNIT = 'axiom-ycsb-postload-shared-cache-bcd-idle-tdwb42h0-d.service'
INITIAL_COORDINATOR = 'axiom-ycsb-shared-cache-idle-tdwb42h0.service'
ARMS = {'E': 200000000, 'F': 1000000000}
SHA = base.SHA
support = base.support
require, command, digest = support.require, support.command, support.digest
base.INITIAL = INITIAL
base.INITIAL_UNIT = INITIAL_UNIT
base.INITIAL_SHA = SHA
base.ARMS = support.ARMS = ARMS


def runner_text(template):
    old = '[[ $workload == A || $workload == B || $workload == C || $workload == D ]]'
    require(template.count(old) == 1, 'qualified runner guard changed')
    return template.replace(old, '[[ $workload == E || $workload == F ]]')


def prepare():
    old, _ = support.verify_completed(INITIAL, INITIAL_UNIT, 'D', SHA)
    require(old['service_pid'] == '1492006' and old['service_start_ticks'] == '59207369' and
            old['ycsb_pid'] == '1492296' and old['ycsb_start_ticks'] == '59214353' and
            old['finished_utc'] == '2026-09-23T17:21:41Z', 'exact completed D identity changed')
    require(support.live(INITIAL_COORDINATOR) == {'MainPID': '0', 'ActiveState': 'inactive'},
            'previous coordinator remains active')
    previous_campaign = json.loads((INITIAL.parents[1] / 'campaign-status.json').read_text())
    require(previous_campaign['state'] == 'COMPLETE' and
            set(previous_campaign['completed']) == {'A', 'B', 'C', 'D'}, 'previous sweep incomplete')
    require('100% tests passed, 0 tests failed out of 38' in
            (INITIAL / 'qualified-gates.log').read_text(), 'qualified gates changed')
    # E can run longer and emit more scan/fold telemetry than point workloads.
    free = shutil.disk_usage('/home/ubuntu').free
    require(free >= (768 + 2 * 220) * 2**20, 'insufficient E/F result headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-ef.20260923.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = 'idle-ef-' + root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-shared-cache-' + tag + '.service'
    for name in ('validate.py', 'verify_full_cache.py', 'verify_fold_policy.py', 'verify_workspace.py',
                 'progress.py', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh',
                 'source-commit.txt', 'source.patch', 'source-additions.tar.gz', 'build-config.txt',
                 'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log'):
        shutil.copy2(INITIAL / name, root / name)
    for name in ('ycsb', 'source.tar.gz'):
        os.link(INITIAL / name, root / name)
    for name in ('bcd_campaign.py', 'test_bcd_campaign.py', 'idle_campaign.py', 'ef_campaign.py',
                 'test_ef_campaign.py', 'ef-decision-record.md', 'live_full.py', 'idle_live.py',
                 'analyze_cache_sharing.py'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'ef-decision-record.md', root / 'decision-record.md')
    (root / 'runner.sh').write_text(runner_text((INITIAL / 'runner.sh').read_text()))
    command('bash', '-n', str(root / 'runner.sh'))
    for script, args in (('validate.py', ['--self-test']), ('verify_full_cache.py', ['--self-test']),
                         ('test_bcd_campaign.py', []), ('test_ef_campaign.py', [])):
        result = subprocess.run(['python3', '-B', str(root / script), *args], capture_output=True, text=True)
        (root / (script + '.tests.log')).write_text(result.stdout + result.stderr)
        require(result.returncode == 0, script + ': ' + result.stderr)
    config = dict(root=str(root), tag=tag, unit=unit, arms=ARMS, initial=str(INITIAL),
                  initial_unit=INITIAL_UNIT, initial_status_sha256=digest(INITIAL / 'tracked-service.status'),
                  binary_sha256=SHA, implementation_version='V39-idle-write-pipeline-cache',
                  authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  initial_root_free_bytes=free, fresh_load_per_workload=True,
                  no_implementation_changes=True, no_new_control=True, no_stop_request=True,
                  controls={}, comparison_note='No same-configuration sharing E/F controls exist; report standalone results.')
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group',
            '/usr/bin/python3', '-B', str(root / 'ef_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=True, arms=ARMS), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--launch', action='store_true')
    action.add_argument('--run', action='store_true')
    args = parser.parse_args()
    base.run() if args.run else prepare()
