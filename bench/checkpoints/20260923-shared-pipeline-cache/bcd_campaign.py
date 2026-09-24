#!/usr/bin/env python3
"""Run the authorized B/C/D sweep using the frozen, qualified A implementation.

Each child independently verifies its exact completed predecessor before
replacing raw scratch. Coordinator survives connection resets; no auto retry,
no stop authority, and no continuation past a failed child.
"""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
A = pathlib.Path('/home/ubuntu/axiom-shared-cache-1x.20260923.wgcngt8y')
SHA = 'b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4'
ARMS = {'B': 1000000000, 'C': 500000000, 'D': 1000000000}


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def command(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def live(unit):
    return dict(line.split('=', 1) for line in command('systemctl', '--user', 'show', unit,
                '-p', 'ActiveState', '-p', 'MainPID').splitlines())


def freeze(root, name, paths):
    (root / name).write_text(''.join(f'{digest(p)}  {p}\n' for p in sorted(set(paths))))


def verify_completed(root, expected_unit, letter, expected_sha=None):
    require(root.is_dir() and root.resolve() == root, 'aliased predecessor')
    s = fields(root / 'tracked-service.status')
    expected = dict(state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
                    unit=expected_unit, result_dir=str(root), workload_letter=letter)
    require(all(s.get(k) == v for k, v in expected.items()), 'incomplete/wrong predecessor')
    require(live(expected_unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'predecessor active')
    require(all(s.get(k, '').isdigit() and not pathlib.Path('/proc', s[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'predecessor process remains')
    require(all(s.get(k, '').isdigit() for k in ('service_start_ticks', 'ycsb_start_ticks')), 'missing ticks')
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=root)
    if (root / 'analysis-results.sha256').exists():
        command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root)
    summary = json.loads((root / 'summary.json').read_text())
    require(summary['validation'] == 'PASS' and summary['records'] == 5000000000 and
            summary['transactions'] == ARMS.get(letter, 1000000000) and
            summary['workload'] == letter and summary['cache_share_pipeline'] is True and
            summary['cache_obligatory_floor_bytes'] == 65536 and summary['wal_enabled'] is False and
            summary['axiom_target_fpr'] == '0.025', 'predecessor settings mismatch')
    require(digest(root / 'ycsb') == (expected_sha or SHA), 'predecessor binary changed')
    return s, summary


def runner_text(template):
    old = '[[ $workload == A ]] || fail unrequested-workload'
    new = '[[ $workload == B || $workload == C || $workload == D ]] || fail unrequested-workload'
    require(template.count(old) == 1, 'workload guard template changed')
    template = template.replace(old, new)
    old = 'axiom-ycsb-postload-shared-cache-1x-*.service'
    require(template.count(old) == 1, 'service guard template changed')
    return template.replace(old, 'axiom-ycsb-postload-shared-cache-bcd-*.service')


def publish(root, state, **values):
    tmp = root / 'campaign-status.json.new'
    tmp.write_text(json.dumps(dict(state=state,
        updated_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), **values), indent=2) + '\n')
    os.replace(tmp, root / 'campaign-status.json')


def prepare_arm(root, config, letter, prior, old):
    result = root / 'runs' / letter
    result.mkdir()
    unit = f"axiom-ycsb-postload-shared-cache-bcd-{config['tag']}-{letter.lower()}.service"
    for name in ('runner.sh', 'validate.py', 'verify_full_cache.py', 'verify_fold_policy.py',
                 'verify_workspace.py', 'progress.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'decision-record.md', 'source-commit.txt',
                 'source.patch', 'source-additions.tar.gz', 'build-config.txt',
                 'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log'):
        shutil.copy2(root / name, result / name)
    for name in ('ycsb', 'source.tar.gz'):
        os.link(root / name, result / name)
    identity = dict(unit=unit, workload=letter, expected_binary_sha256=config.get('binary_sha256', SHA),
                    implementation_version=config.get('implementation_version', 'V39-shared-pipeline-cache'), target_fpr='0.025',
                    source_commit=(result / 'source-commit.txt').read_text().strip(),
                    predecessor=str(prior), prior_unit=old['unit'],
                    prior_service_pid=old['service_pid'], prior_service_ticks=old['service_start_ticks'],
                    prior_ycsb_pid=old['ycsb_pid'], prior_ycsb_ticks=old['ycsb_start_ticks'],
                    predecessor_terminal_kind='completed')
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    previous = [prior / name for name in ('tracked-service.status', 'input.sha256', 'manifest.sha256',
                                         'completed-results.sha256', 'summary.json')]
    previous += [prior / line.split(None, 1)[1]
                 for line in (prior / 'completed-results.sha256').read_text().splitlines()]
    freeze(result, 'predecessor.sha256', previous)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
            '--property=LimitNOFILE=1048576',
            f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
            '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    (result / 'launch.json').write_text(json.dumps(dict(root=str(result), unit=unit, argv=argv,
        authorized_by=str(root / 'campaign.json'), workload=letter, records=5000000000,
        operations=ARMS[letter], load_clients=16, workload_clients=96, binary_sha256=config.get('binary_sha256', SHA),
        memtable_bytes=11960320, pipeline_bytes=637534208, obligatory_cache_bytes=65536,
        cache_share_pipeline=True, target_fpr='0.025', wal_enabled=False, predecessor=str(prior)), indent=2) + '\n')
    freeze(result, 'input.sha256', [p for p in result.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    command('bash', '-n', str(result / 'runner.sh'))
    return result, unit, argv


def prepare():
    initial_unit = 'axiom-ycsb-postload-shared-cache-1x-wgcngt8y.service'
    old, _ = verify_completed(A, initial_unit, 'A')
    require(old['service_pid'] == '1123496' and old['service_start_ticks'] == '55726391' and
            old['ycsb_pid'] == '1123768' and old['ycsb_start_ticks'] == '55733375' and
            old['finished_utc'] == '2026-09-23T07:36:50Z', 'wrong completed A identity')
    # New packet uses hardlinks for immutable large artifacts. Reserve110MiB
    # per arm for logs/samples (A used <80MiB), plus the existing768MiB floor.
    free = shutil.disk_usage('/home/ubuntu').free
    require(free >= (768 + 3 * 110) * 2**20, 'insufficient whole-sweep result headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-shared-cache-bcd.20260923.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-shared-cache-bcd-' + tag + '.service'
    for name in ('validate.py', 'verify_full_cache.py', 'verify_fold_policy.py', 'verify_workspace.py',
                 'progress.py', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh',
                 'source-commit.txt', 'source.patch', 'source-additions.tar.gz', 'build-config.txt',
                 'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log'):
        shutil.copy2(A / name, root / name)
    for name in ('ycsb', 'source.tar.gz'):
        os.link(A / name, root / name)
    for name in ('bcd_campaign.py', 'test_bcd_campaign.py', 'bcd-decision-record.md',
                 'live_full.py', 'analyze_cache_sharing.py'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'bcd-decision-record.md', root / 'decision-record.md')
    (root / 'runner.sh').write_text(runner_text((A / 'runner.sh').read_text()))
    for script in ('validate.py', 'verify_full_cache.py'):
        result = subprocess.run(['python3', '-B', str(root / script), '--self-test'], capture_output=True, text=True)
        (root / (script + '.tests.log')).write_text(result.stdout + result.stderr)
        require(result.returncode == 0, 'validator tests failed')
    result = subprocess.run(['python3', '-B', str(root / 'test_bcd_campaign.py')], capture_output=True, text=True)
    (root / 'campaign.tests.log').write_text(result.stdout + result.stderr)
    require(result.returncode == 0, result.stderr)
    config = dict(root=str(root), tag=tag, unit=unit, arms=ARMS, initial=str(A),
                  initial_unit=initial_unit, initial_status_sha256=digest(A / 'tracked-service.status'),
                  binary_sha256=SHA, authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  initial_root_free_bytes=free, fresh_load_per_workload=True,
                  no_implementation_changes=True, no_new_control=True, no_stop_request=True)
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group',
            '/usr/bin/python3', '-B', str(root / 'bcd_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=True, arms=ARMS), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    require(config['root'] == str(root) and config['arms'] == ARMS and config['binary_sha256'] == SHA,
            'campaign plan changed')
    require(live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    require(not (root / 'campaign-status.json').exists(), 'no automatic campaign restart')
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    prior = pathlib.Path(config['initial'])
    prior_unit, prior_letter = config['initial_unit'], 'A'
    require(digest(prior / 'tracked-service.status') == config['initial_status_sha256'], 'initial identity changed')
    completed, active = {}, {}
    try:
        for letter in ARMS:
            old, _ = verify_completed(prior, prior_unit, prior_letter)
            result, unit, argv = prepare_arm(root, config, letter, prior, old)
            active = dict(active_arm=letter, result_dir=str(result), unit=unit,
                          tracked_status=str(result / 'tracked-service.status'))
            publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while True:
                state = live(unit)
                if state['ActiveState'] not in ('active', 'activating', 'deactivating'):
                    break
                progress = {}
                if (result / 'tracked-service.status').exists():
                    s = fields(result / 'tracked-service.status')
                    require(s.get('unit') == unit and state['MainPID'] in ('0', s.get('service_pid')),
                            'child identity changed')
                    progress = json.loads(command('python3', '-B', str(result / 'progress.py')))
                publish(root, 'RUNNING', completed=completed, progress=progress, **active)
                time.sleep(10)
            _, summary = verify_completed(result, unit, letter)
            completed[letter] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                                    resources=summary['whole_process_resources'])
            prior, prior_unit, prior_letter = result, unit, letter
        publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--prepare-and-launch', action='store_true')
    action.add_argument('--run', action='store_true')
    args = parser.parse_args()
    prepare() if args.prepare_and_launch else run()
