#!/usr/bin/env python3
"""Qualified Splinter mixed-profile follow-up; no stop/retry/restart authority."""
import argparse
import datetime
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

import competitor_profiles
import static_campaign

support = static_campaign.support
HERE = pathlib.Path(__file__).resolve().parent
BASE = pathlib.Path('/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8')
PRIOR = pathlib.Path('/home/ubuntu/axiom-eval-static.20260923.31r5rjbe')
BINARY_SHA = '382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f'
LIBRARY_SHA = 'f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe'
ARMS = {'qualify-mixed': (10000000, 20000000), 'mixed': (5000000000, 1000000000)}


def foreground_predecessor(prior):
    """Bind a new follow-up to one exact run, never to an old stop request."""
    candidate = json.loads((prior / 'candidate.json').read_text())
    support.require(prior.resolve() == prior and candidate['root'] == str(prior) and
        candidate['candidate'] == 'foreground-byte-folds' and
        candidate['qualification_only'] is False and candidate['records'] == 5000000000 and
        candidate['operations'] == 1000000000, 'wrong foreground predecessor')
    status = support.fields(prior / 'tracked-service.status')
    support.require(status.get('unit') == candidate['unit'] and status.get('result_dir') == str(prior) and
        status.get('state') in ('RUNNING', 'EXITED'), 'foreground predecessor is not running/completed')
    keys = ('unit', 'result_dir', 'started_utc', 'service_pid', 'service_start_ticks',
            'ycsb_pid', 'ycsb_start_ticks', 'wrapper_pid')
    support.require(all(status.get(k) for k in keys) and
        all(status[k].isdigit() for k in keys[3:]), 'missing foreground process identities')
    return dict(prior=str(prior), prior_kind='foreground-candidate',
                prior_candidate_sha256=support.digest(prior / 'candidate.json'),
                prior_identity={k: status[k] for k in keys})


def verify_completed(result, unit, records, operations, *, expected_library_sha=None):
    status = support.fields(result / 'tracked-service.status')
    expected = dict(unit=unit, result_dir=str(result), state='EXITED', exit='0',
        validation='PASS', permission_restore='PASS', workload_letter='M1',
        records=str(records), operations=str(operations))
    support.require(result.resolve() == result and all(status.get(k) == v for k, v in expected.items()),
                    'wrong/incomplete Splinter arm')
    support.require(support.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'arm active')
    for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        support.require(status.get(key, '').isdigit() and not pathlib.Path('/proc', status[key]).exists(),
                        'arm process remains')
    support.require(all(status.get(k, '').isdigit() for k in ('service_start_ticks', 'ycsb_start_ticks')),
                    'missing start ticks')
    for manifest in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        support.command('sha256sum', '--check', '--quiet', manifest, cwd=result)
    summary = json.loads((result / 'summary.json').read_text())
    support.require(summary['validation'] == 'PASS' and summary['engine'] == 'splinter' and
        summary['workload'] == 'M1' and summary['records'] == records and
        summary['transactions'] == operations and summary['wal_enabled'] is False and
        summary['qualification_only'] is (records == 10000000) and
        summary['cache_capacity_bytes'] == 6442450944 and
        sum(summary['mixed_logical_counts'].values()) == operations, 'wrong result contract')
    support.require(support.digest(result / 'ycsb') == BINARY_SHA and
                    support.digest(result / 'libsplinterdb.so') == (expected_library_sha or LIBRARY_SHA),
                    'engine changed')
    return status, summary


def prepare_arm(root, config, name, records, prior, old):
    result = root / 'runs' / name
    result.mkdir()
    unit = 'axiom-ycsb-eval-splinter-mixed-' + config['tag'] + '-' + name + '.service'
    for filename in config['run_files']:
        os.link(root / filename, result / filename)
    identity = dict(unit=unit, workload='M1', records=str(records), campaign_root=str(result),
        expected_binary_sha256=BINARY_SHA, expected_library_sha256=LIBRARY_SHA,
        predecessor=str(prior), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], prior_wrapper_pid=old['wrapper_pid'],
        discard_bytes='1211180777472')
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    previous = [prior / filename for filename in ('tracked-service.status', 'input.sha256',
        'manifest.sha256', 'completed-results.sha256', 'summary.json')]
    previous += [prior / line.split(None, 1)[1]
                 for line in (prior / 'completed-results.sha256').read_text().splitlines()]
    support.freeze(result, 'predecessor.sha256', previous)
    if records == 5000000000:
        qualification = result / 'qualification'
        qualification.mkdir()
        os.link(prior / 'summary.json', qualification / 'fresh-result.json')
        support.freeze(result, 'qualification/fresh-results.sha256', [qualification / 'fresh-result.json'])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    (result / 'launch.json').write_text(json.dumps(dict(unit=unit, result=str(result), argv=argv,
        authorized_by=str(root / 'campaign.json'), records=records, workload='M1',
        no_stop_request=True, predecessor=str(prior)), indent=2) + '\n')
    support.freeze(result, 'input.sha256', [path for path in result.rglob('*') if path.is_file()])
    support.command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    support.command('bash', '-n', str(result / 'runner.sh'))
    return result, unit, argv


def prepare(after_foreground=None):
    previous = (foreground_predecessor(after_foreground) if after_foreground else
        dict(prior=str(PRIOR), prior_kind='static-campaign',
             prior_campaign_sha256=support.digest(PRIOR / 'campaign.json')))
    support.require(shutil.disk_usage('/home/ubuntu').free >= 1024 * 2**20, 'root headroom')
    for manifest in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        support.command('sha256sum', '--check', '--quiet', manifest, cwd=BASE)
    support.require(support.digest(BASE / 'ycsb') == BINARY_SHA and
                    support.digest(BASE / 'libsplinterdb.so') == LIBRARY_SHA, 'baseline hashes')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-eval-splinter-mixed.20260923.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-splinter-mixed-' + tag + '.service'
    copied = ('workload.properties', 'sample_process_system_io.sh',
              'ycsb', 'libsplinterdb.so')
    for name in copied:
        os.link(BASE / name, root / name)
    shutil.copy2(HERE.parents[2] / 'bench/stop_tracked_ycsb_run.sh', root / 'stop_tracked_ycsb_run.sh')
    for name in ('splinter_mixed_campaign.py', 'competitor_profiles.py', 'static_campaign.py',
                 'test_competitor_profiles.py', 'test_splinter_mixed_campaign.py',
                 'competitor-decision-record.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(pathlib.Path(support.__file__), root / 'bcd_campaign.py')
    shutil.copy2(HERE / 'validate.py', root / 'validate_ycsb_5b.py')
    shutil.copy2(BASE / 'runner.sh', root / 'qualified-runner.txt')
    shutil.copy2(BASE / 'validate.py', root / 'qualified-validator.txt')
    (root / 'runner.sh').write_text(competitor_profiles.splinter_runner((BASE / 'runner.sh').read_text()))
    (root / 'validate.py').write_text(competitor_profiles.splinter_validator((BASE / 'validate.py').read_text()))
    (root / 'progress.py').write_text(static_campaign.progress_text((BASE / 'progress.py').read_text()))
    support.command('bash', '-n', str(root / 'runner.sh'))
    for test in ('test_competitor_profiles.py', 'test_splinter_mixed_campaign.py'):
        checked = subprocess.run([sys.executable, '-B', str(root / test)], capture_output=True, text=True)
        (root / (test + '.log')).write_text(checked.stdout + checked.stderr)
        support.require(checked.returncode == 0, 'frozen tests failed: ' + checked.stderr)
    config = dict(root=str(root), unit=unit, tag=tag, arms=ARMS, **previous,
        binary_sha256=BINARY_SHA, library_sha256=LIBRARY_SHA,
        authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        authorization='Comprehensive evaluation: qualified competitors after exact completed Axiom predecessor.',
        no_engine_changes=True, no_stop_request=True,
        run_files=[*copied, 'stop_tracked_ycsb_run.sh', 'runner.sh', 'validate.py', 'validate_ycsb_5b.py', 'progress.py',
                   'competitor-decision-record.md'])
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(root / 'splinter_mixed_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, state='WAITING_FOR_AXIOM',
                         predecessor=config['prior']), indent=2))


def wait_for_foreground(root, config):
    prior = pathlib.Path(config['prior'])
    support.require(support.digest(prior / 'candidate.json') == config['prior_candidate_sha256'],
                    'preceding candidate changed')
    candidate = json.loads((prior / 'candidate.json').read_text())
    while True:
        status = support.fields(prior / 'tracked-service.status')
        support.require(all(status.get(k) == v for k, v in config['prior_identity'].items()),
                        'preceding candidate process identity changed')
        support.require(status.get('state') in ('RUNNING', 'EXITED') and
                        status.get('exit', '0') == '0', 'preceding candidate failed/stopped')
        live = support.live(candidate['unit'])
        support.require(live['MainPID'] in ('0', status['service_pid']),
                        'preceding candidate service identity changed')
        if live == {'MainPID': '0', 'ActiveState': 'inactive'}:
            support.require(status['state'] == 'EXITED', 'preceding candidate vanished')
            break
        support.publish(root, 'WAITING_FOR_AXIOM', completed={}, prior=str(prior),
                        prior_active_arm='foreground-byte-M1-on')
        time.sleep(10)
    static_campaign.SHA = candidate['binary_sha256']
    old, _ = static_campaign.verify_completed(prior, candidate['unit'], static_campaign.ARMS['M1-on'])
    support.require('scan_fold_demand=foreground_bytes idle_delay_scope=l0_close' in
                    (prior / 'run.log').read_text(), 'wrong preceding policy')
    return prior, old


def wait_for_prior(root, config):
    if config.get('prior_kind') == 'foreground-candidate':
        return wait_for_foreground(root, config)
    support.require(support.digest(PRIOR / 'campaign.json') == config['prior_campaign_sha256'],
                    'preceding campaign changed')
    original = json.loads((PRIOR / 'campaign.json').read_text())
    while True:
        status = json.loads((PRIOR / 'campaign-status.json').read_text())
        support.require(status['state'] in ('RUNNING', 'LAUNCHING', 'COMPLETE'),
                        'preceding campaign did not complete: ' + status['state'])
        if status['state'] == 'COMPLETE' and support.live(original['unit']) == {
                'MainPID': '0', 'ActiveState': 'inactive'}:
            break
        support.publish(root, 'WAITING_FOR_AXIOM_QUEUE', completed={}, prior=str(PRIOR),
                        prior_active_arm=status.get('active_arm'))
        time.sleep(10)
    old = None
    for name, arm in static_campaign.ARMS.items():
        previous = PRIOR / 'runs' / name
        unit = support.fields(previous / 'tracked-service.status')['unit']
        old, _ = static_campaign.verify_completed(previous, unit, arm)
    return PRIOR / 'runs/F-off', old


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    support.require(config['root'] == str(root) and
                    (config.get('prior_kind') == 'foreground-candidate' or config['prior'] == str(PRIOR)) and
                    config['arms'] == {k: list(v) for k, v in ARMS.items()}, 'wrong campaign')
    support.require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    support.require(not (root / 'campaign-status.json').exists(), 'no automatic restart')
    support.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    completed, active = {}, {}
    try:
        prior, old = wait_for_prior(root, config)
        for name, (records, operations) in ARMS.items():
            support.require(shutil.disk_usage(root).free >= 1024 * 2**20, 'root headroom')
            result, unit, argv = prepare_arm(root, config, name, records, prior, old)
            active = dict(active_arm=name, result_dir=str(result), unit=unit)
            support.publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while support.live(unit)['ActiveState'] in ('active', 'activating', 'deactivating'):
                support.publish(root, 'RUNNING', completed=completed, **active)
                time.sleep(10)
            old, summary = verify_completed(result, unit, records, operations)
            completed[name] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                                   resources=summary['whole_process_resources'])
            prior = result
        support.publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        support.publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--run', action='store_true')
    parser.add_argument('--after-foreground', type=pathlib.Path,
                        help='queue after this exact full foreground-policy candidate')
    args = parser.parse_args()
    support.require(args.launch or args.after_foreground is None, 'predecessor is a launch-only option')
    prepare(args.after_foreground.resolve() if args.after_foreground else None) if args.launch else run()
