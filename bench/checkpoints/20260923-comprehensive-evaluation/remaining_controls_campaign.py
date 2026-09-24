#!/usr/bin/env python3
"""Missing cache-sharing controls, serially after the exact full Rocks run.

Reuse each sharing-on reference's binary. M1 uses the foreground-byte policy;
E/F isolate sharing on their earlier, identical archived policy/build. No new
sharing-on control, engine change, stop, retry or database-file deletion.
"""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

import rocks_mixed_campaign as rocks
import static_campaign as static

HERE = pathlib.Path(__file__).resolve().parent
support = static.support
require, command, digest = support.require, support.command, support.digest
MODERN = pathlib.Path('/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr')
LEGACY = pathlib.Path('/home/ubuntu/axiom-eval-static.20260923.31r5rjbe/runs/qualify-M1-off')
EF = pathlib.Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs')
RAW_PRIOR = pathlib.Path('/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed')
PROFILES = {
    'foreground': dict(source=str(MODERN), sha='46d47622d62ced593c2595680d6c02972f03becd45325f322cfd23bd555e06e3'),
    'ef-matched': dict(source=str(LEGACY), sha='124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174'),
}
ARMS = {
    'qualify-M1-off': dict(workload='M1', records=10000000, operations=20000000, sharing=False, profile='foreground'),
    'M1-off': dict(workload='M1', records=5000000000, operations=1000000000, sharing=False, profile='foreground'),
    'E-off': dict(workload='E', records=5000000000, operations=200000000, sharing=False, profile='ef-matched'),
    'F-off': dict(workload='F', records=5000000000, operations=1000000000, sharing=False, profile='ef-matched'),
}
FILES = ('runner.sh', 'validate.py', 'verify_cache_mode.py', 'verify_full_cache.py',
    'verify_fold_policy.py', 'verify_workspace.py', 'sample_process_system_io.sh',
    'stop_tracked_ycsb_run.sh', 'progress.py', 'decision-record.md', 'source-commit.txt',
    'source.patch', 'source.tar.gz', 'source-additions.tar.gz', 'build-config.txt',
    'qualified-gates.log', 'ycsb')


def create(path, value):
    with path.open('x') as stream:
        stream.write(value)


def space_required(arms, rocks_reserve=False):
    return (768 + sum(30 if arm['records'] == 10000000 else 220 for arm in arms)
            + (128 if rocks_reserve else 0)) * 2**20


def verify_reference(root, workload, records, operations, sha, sharing):
    status = support.fields(root / 'tracked-service.status')
    require(status.get('state') == 'EXITED' and status.get('exit') == '0' and
        status.get('validation') == 'PASS' and status.get('permission_restore') == 'PASS' and
        status.get('result_dir') == str(root), 'reference not completed')
    require(support.live(status['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'reference active')
    require(all(status.get(k, '').isdigit() and not pathlib.Path('/proc', status[k]).exists()
        for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'reference process remains')
    for manifest in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        command('sha256sum', '--check', '--quiet', manifest, cwd=root)
    report = json.loads((root / 'summary.json').read_text())
    require(report['validation'] == 'PASS' and report['engine'] == 'axiom' and
        report['records'] == records and report['transactions'] == operations and
        report['workload'] == workload and report['cache_share_pipeline'] is sharing and
        report['cache_obligatory_floor_bytes'] == 65536 and report['wal_enabled'] is False and
        report['axiom_target_fpr'] == '0.025' and report['axiom_rolling_bottom'] is True and
        digest(root / 'ycsb') == sha, 'reference contract/build mismatch')
    return status


def bind_rocks(prior):
    require(prior.resolve() == prior and prior.parent.name == 'runs', 'wrong Rocks predecessor path')
    config = json.loads((prior.parent.parent / 'campaign.json').read_text())
    status = support.fields(prior / 'tracked-service.status')
    require(config['root'] == str(prior.parent.parent) and config['binary_sha256'] == rocks.BINARY_SHA and
        status.get('engine') == 'rocks' and status.get('workload_letter') == 'M1' and
        status.get('records') == '5000000000' and status.get('operations') == '1000000000' and
        status.get('state') in ('RUNNING', 'EXITED') and status.get('exit', '0') == '0' and
        status.get('result_dir') == str(prior) and
        status.get('unit', '').startswith('axiom-ycsb-eval-rocks-mixed-'), 'wrong Rocks predecessor')
    keys = rocks.IDENTITY_KEYS
    require(all(status.get(k) for k in keys) and all(status[k].isdigit() for k in keys[3:]),
            'missing exact Rocks identities')
    return dict(rocks_prior=str(prior), rocks_campaign_sha256=digest(prior.parent.parent / 'campaign.json'),
                rocks_identity={k: status[k] for k in keys})


def wait_for_rocks(root, config):
    prior = pathlib.Path(config['rocks_prior'])
    require(digest(prior.parent.parent / 'campaign.json') == config['rocks_campaign_sha256'],
            'Rocks campaign changed')
    expected = config['rocks_identity']
    while True:
        status = support.fields(prior / 'tracked-service.status')
        require(all(status.get(k) == v for k, v in expected.items()), 'Rocks identity changed')
        require(status.get('state') in ('RUNNING', 'EXITED') and status.get('exit', '0') == '0',
                'Rocks failed/stopped')
        live = support.live(expected['unit'])
        require(live['ActiveState'] in ('active', 'activating', 'deactivating', 'inactive'),
                'Rocks unit failed')
        require(live['MainPID'] in ('0', expected['service_pid']), 'Rocks service replaced')
        if live == {'MainPID': '0', 'ActiveState': 'inactive'}:
            require(status['state'] == 'EXITED', 'Rocks vanished')
            break
        support.publish(root, 'WAITING_FOR_ROCKS', completed={}, predecessor=str(prior))
        time.sleep(10)
    rocks.verify_completed(prior, expected['unit'], 5000000000, 1000000000)
    support.freeze(root, 'serial-predecessor.sha256', [prior / f for f in
        ('tracked-service.status', 'manifest.sha256', 'completed-results.sha256', 'summary.json')])


def prepare_arm(root, config, name, arm, prior, old):
    result = root / 'runs' / name
    result.mkdir()
    profile = root / 'profiles' / arm['profile']
    unit = 'axiom-ycsb-eval-static-controls-' + config['tag'] + '-' + name.lower() + '.service'
    for filename in FILES:
        os.link(profile / filename, result / filename)
    os.link(root / 'serial-predecessor.sha256', result / 'serial-predecessor.sha256')
    identity = dict(unit=unit, workload=arm['workload'], records=str(arm['records']), sharing='false',
        expected_binary_sha256=PROFILES[arm['profile']]['sha'],
        implementation_version='V39-matched-sharing-off-' + arm['profile'], predecessor=str(prior),
        prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    create(result / 'run-identity.env', ''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    previous = [prior / f for f in ('tracked-service.status', 'input.sha256', 'manifest.sha256',
                                   'completed-results.sha256', 'summary.json')]
    previous += [prior / line.split(None, 1)[1]
        for line in (prior / 'completed-results.sha256').read_text().splitlines()]
    support.freeze(result, 'predecessor.sha256', previous)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    create(result / 'launch.json', json.dumps(dict(root=str(result), unit=unit, argv=argv,
        authorized_by=str(root / 'campaign.json'), arm=arm, no_stop_request=True,
        raw_predecessor=str(prior), serial_predecessor=config['rocks_prior']), indent=2) + '\n')
    support.freeze(result, 'input.sha256', [p for p in result.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    command('bash', '-n', str(result / 'runner.sh'))
    return result, unit, argv


def prepare(rocks_prior):
    bound = bind_rocks(rocks_prior)
    require(shutil.disk_usage('/home/ubuntu').free >= space_required(ARMS.values(), rocks_reserve=True),
            'insufficient reserved evidence space for controls and active Rocks')
    references = {'M1-off': MODERN, 'E-off': EF / 'E', 'F-off': EF / 'F'}
    for name, reference in references.items():
        arm = ARMS[name]
        verify_reference(reference, arm['workload'], arm['records'], arm['operations'],
                         PROFILES[arm['profile']]['sha'], True)
    verify_reference(LEGACY, 'M1', 10000000, 20000000, PROFILES['ef-matched']['sha'], False)
    raw_status = support.fields(RAW_PRIOR / 'tracked-service.status')
    rocks.splinter.verify_completed(RAW_PRIOR, raw_status['unit'], 5000000000, 1000000000,
        expected_library_sha=rocks.QUALIFIED_SPLINTER_LIBRARIES[1])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-eval-sharing-controls.20260924.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    (root / 'profiles').mkdir()
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-controls-' + tag + '.service'
    for name, settings in PROFILES.items():
        source = pathlib.Path(settings['source'])
        target = root / 'profiles' / name
        target.mkdir()
        for filename in FILES:
            if filename != 'runner.sh':
                os.link(source / filename, target / filename)
        # An independent serial dependency must finish before raw-device reuse.
        # Preserve the qualified runner's actual workload and native gates.
        runner = static.replace_one((source / 'runner.sh').read_text(),
            'sha256sum -c predecessor.sha256',
            'sha256sum -c predecessor.sha256\nsha256sum -c serial-predecessor.sha256')
        create(target / 'runner.sh', runner)
        command('bash', '-n', str(target / 'runner.sh'))
    for filename in ('remaining_controls_campaign.py', 'test_remaining_controls_campaign.py',
                     'rocks_mixed_campaign.py', 'splinter_mixed_campaign.py', 'static_campaign.py',
                     'competitor_profiles.py'):
        shutil.copy2(HERE / filename, root / filename)
    shutil.copy2(pathlib.Path(support.__file__), root / 'bcd_campaign.py')
    support.freeze(root, 'comparison-references.sha256', [reference / filename
        for reference in (*references.values(), LEGACY) for filename in
        ('tracked-service.status', 'input.sha256', 'manifest.sha256', 'completed-results.sha256', 'summary.json', 'ycsb')])
    tested = subprocess.run([sys.executable, '-B', str(root / 'test_remaining_controls_campaign.py')],
                            capture_output=True, text=True)
    create(root / 'coordinator-tests.log', tested.stdout + tested.stderr)
    require(tested.returncode == 0, 'control coordinator tests: ' + tested.stderr)
    config = dict(root=str(root), tag=tag, unit=unit, arms=ARMS, profiles=PROFILES, **bound,
        raw_predecessor=str(RAW_PRIOR), raw_predecessor_identity=raw_status,
        controls={name: str(reference) for name, reference in references.items()},
        qualification_reused_for_ef=str(LEGACY), no_stop_request=True, no_engine_changes=True,
        authorization='Comprehensive evaluation: execute already authorized missing matched sharing-off controls.',
        caveat='M1 uses the foreground-byte policy; E/F isolate sharing on their exact earlier archived policy. '
               'Do not present E/F as tests of the later foreground-byte-fold change.')
    create(root / 'campaign.json', json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.rglob('*') if p.is_file()])
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(root / 'remaining_controls_campaign.py'), '--run'], check=True)
    print(json.dumps(dict(root=str(root), unit=unit, state='WAITING_FOR_ROCKS', arms=ARMS), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    require(config['root'] == str(root) and config['arms'] == ARMS and config['profiles'] == PROFILES,
            'wrong control campaign')
    require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'control coordinator identity')
    require(not (root / 'campaign-status.json').exists(), 'no automatic restart')
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    completed, active = {}, {}
    try:
        wait_for_rocks(root, config)
        command('sha256sum', '--check', '--quiet', 'comparison-references.sha256', cwd=root)
        prior = RAW_PRIOR
        old = support.fields(prior / 'tracked-service.status')
        require(old == config['raw_predecessor_identity'], 'raw predecessor changed')
        rocks.splinter.verify_completed(prior, old['unit'], 5000000000, 1000000000,
            expected_library_sha=rocks.QUALIFIED_SPLINTER_LIBRARIES[1])
        for index, (name, arm) in enumerate(ARMS.items()):
            # Never fill root or weaken evidence collection to finish an arm.
            required = space_required(list(ARMS.values())[index:])
            while shutil.disk_usage(root).free < required:
                support.publish(root, 'WAITING_FOR_EVIDENCE_SPACE', completed=completed,
                    next_arm=name, required_free_bytes=required,
                    note='No deletion/compression in coordinator; preserve evidence and resolve space separately.')
                time.sleep(10)
            result, unit, argv = prepare_arm(root, config, name, arm, prior, old)
            active = dict(active_arm=name, result_dir=str(result), unit=unit,
                          qualification_only=arm['records'] == 10000000)
            support.publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while support.live(unit)['ActiveState'] in ('active', 'activating', 'deactivating'):
                support.publish(root, 'RUNNING', completed=completed, **active)
                time.sleep(10)
            static.SHA = PROFILES[arm['profile']]['sha']
            old, summary = static.verify_completed(result, unit, arm)
            completed[name] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                resources=summary['whole_process_resources'], profile=arm['profile'],
                sharing_on_reference=config['controls'].get(name))
            prior = result
        support.publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        support.publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch-after-rocks', type=pathlib.Path)
    choice.add_argument('--run', action='store_true')
    args = parser.parse_args()
    run() if args.run else prepare(args.launch_after_rocks.resolve())
