#!/usr/bin/env python3
"""Fresh C/A/B/D5B candidate sweep; frozen implementation, no new controls."""
import argparse
import datetime
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import time

import bcd_campaign as support

HERE = pathlib.Path(__file__).resolve().parent
INITIAL = pathlib.Path('/home/ubuntu/axiom-shared-cache-bcd.20260923.e2y9pmoq/runs/D')
INITIAL_UNIT = 'axiom-ycsb-postload-shared-cache-bcd-e2y9pmoq-d.service'
INITIAL_SHA = 'b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4'
SHA = '124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174'
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-shared-cache-smoke.idle.20260923._5is9ft5')
ARMS = {'C': 500000000, 'A': 1000000000, 'B': 1000000000, 'D': 1000000000}
support.ARMS = ARMS
require, command, digest = support.require, support.command, support.digest


def prepare():
    old, _ = support.verify_completed(INITIAL, INITIAL_UNIT, 'D', INITIAL_SHA)
    require(old['service_pid'] == '1275199' and old['service_start_ticks'] == '58057070' and
            old['ycsb_pid'] == '1275496' and old['ycsb_start_ticks'] == '58064075' and
            old['finished_utc'] == '2026-09-23T14:09:43Z', 'exact initial D identity changed')
    smoke = support.fields(QUALIFIED / 'tracked-service.status')
    require(smoke.get('state') == 'EXITED' and smoke.get('exit') == '0' and
            smoke.get('validation') == 'PASS', 'native qualification incomplete')
    require(support.live(smoke['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'},
            'qualification still active')
    for name in ('input.sha256', 'results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=QUALIFIED)
    require(digest(QUALIFIED / 'ycsb') == SHA, 'qualified binary mismatch')
    require('100% tests passed, 0 tests failed out of 38' in
            (QUALIFIED / 'qualified-gates.log').read_text(), 'qualification gates incomplete')
    free = shutil.disk_usage('/home/ubuntu').free
    require(free >= (768 + len(ARMS) * 110) * 2**20, 'insufficient full-sweep root headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-idle.20260923.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = 'idle-' + root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-shared-cache-' + tag + '.service'
    for name in ('validate.py', 'verify_full_cache.py', 'verify_fold_policy.py', 'verify_workspace.py',
                 'progress.py', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh'):
        shutil.copy2(INITIAL / name, root / name)
    for name in ('source-commit.txt', 'source.patch', 'source-additions.tar.gz', 'build-config.txt',
                 'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log'):
        shutil.copy2(QUALIFIED / name, root / name)
    for name in ('ycsb', 'source.tar.gz'):
        os.link(QUALIFIED / name, root / name)
    for name in ('bcd_campaign.py', 'test_bcd_campaign.py', 'idle_campaign.py',
                 'idle-release-decision.md', 'live_full.py', 'analyze_cache_sharing.py'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'idle-release-decision.md', root / 'decision-record.md')
    runner = (INITIAL / 'runner.sh').read_text()
    guard = '[[ $workload == B || $workload == C || $workload == D ]]'
    require(runner.count(guard) == 1, 'runner workload guard changed')
    runner = runner.replace(guard, '[[ $workload == A || $workload == B || $workload == C || $workload == D ]]')
    (root / 'runner.sh').write_text(runner)
    command('bash', '-n', str(root / 'runner.sh'))
    for script in ('validate.py', 'verify_full_cache.py'):
        result = subprocess.run(['python3', '-B', str(root / script), '--self-test'], capture_output=True, text=True)
        (root / (script + '.tests.log')).write_text(result.stdout + result.stderr)
        require(result.returncode == 0, 'validator tests failed')
    result = subprocess.run(['python3', '-B', str(root / 'test_bcd_campaign.py')], capture_output=True, text=True)
    (root / 'campaign.tests.log').write_text(result.stdout + result.stderr)
    require(result.returncode == 0, result.stderr)
    config = dict(root=str(root), tag=tag, unit=unit, arms=ARMS, initial=str(INITIAL),
                  initial_unit=INITIAL_UNIT, initial_status_sha256=digest(INITIAL / 'tracked-service.status'),
                  binary_sha256=SHA, implementation_version='V39-idle-write-pipeline-cache',
                  authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  initial_root_free_bytes=free, fresh_load_per_workload=True,
                  no_new_control=True, no_stop_request=True,
                  controls=dict(A='/home/ubuntu/axiom-shared-cache-1x.20260923.wgcngt8y',
                                B=str(INITIAL.parent / 'B'), C=str(INITIAL.parent / 'C'), D=str(INITIAL)))
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group',
            '/usr/bin/python3', '-B', str(root / 'idle_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=True, arms=ARMS), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    require(config['root'] == str(root) and config['arms'] == ARMS and config['binary_sha256'] == SHA,
            'campaign plan changed')
    require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    require(not (root / 'campaign-status.json').exists(), 'no automatic campaign restart')
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    prior, prior_unit, prior_letter, prior_sha = INITIAL, INITIAL_UNIT, 'D', INITIAL_SHA
    require(digest(prior / 'tracked-service.status') == config['initial_status_sha256'], 'initial identity changed')
    completed, active = {}, {}
    try:
        for letter in ARMS:
            old, _ = support.verify_completed(prior, prior_unit, prior_letter, prior_sha)
            result, unit, argv = support.prepare_arm(root, config, letter, prior, old)
            active = dict(active_arm=letter, result_dir=str(result), unit=unit,
                          tracked_status=str(result / 'tracked-service.status'))
            support.publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while True:
                state = support.live(unit)
                if state['ActiveState'] not in ('active', 'activating', 'deactivating'):
                    break
                progress = {}
                if (result / 'tracked-service.status').exists():
                    s = support.fields(result / 'tracked-service.status')
                    require(s.get('unit') == unit and state['MainPID'] in ('0', s.get('service_pid')),
                            'child identity changed')
                    progress = json.loads(command('python3', '-B', str(result / 'progress.py')))
                support.publish(root, 'RUNNING', completed=completed, progress=progress, **active)
                time.sleep(10)
            _, summary = support.verify_completed(result, unit, letter, SHA)
            completed[letter] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                                    resources=summary['whole_process_resources'])
            prior, prior_unit, prior_letter, prior_sha = result, unit, letter, SHA
        support.publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        support.publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', action='store_true')
    parser.add_argument('--launch', action='store_true')
    args = parser.parse_args()
    require(args.run != args.launch, 'choose exactly one of --launch/--run')
    run() if args.run else prepare()
