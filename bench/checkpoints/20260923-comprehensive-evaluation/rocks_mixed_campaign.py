#!/usr/bin/env python3
"""Serial qualified Rocks mixed trials; no benchmark stop/retry or DB deletion.

Bind the exact Splinter predecessor before waiting. Both qualification and full
arms retain the qualified filesystem/direct-I/O/memory settings and native
cleanup. Insufficient scratch space waits for explicit, separately verified
retirement of inactive database files; this coordinator never deletes them.
"""
import argparse
import datetime
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import competitor_profiles
import splinter_mixed_campaign as splinter
import static_campaign

support = static_campaign.support
HERE = pathlib.Path(__file__).resolve().parent
BASE = pathlib.Path('/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2')
BASE_RUN = BASE / 'runs/rocks-A.Y8E3XO74'
BINARY_SHA = 'd474b371c4184ccbcb5624cb856555506aee170f33cf1bf89d91dcad41dc4656'
ARMS = {'qualify-mixed': (10000000, 20000000), 'mixed': (5000000000, 1000000000)}
SPACE_REQUIRED = 1649267441664
IDENTITY_KEYS = ('unit', 'result_dir', 'started_utc', 'service_pid',
                 'service_start_ticks', 'ycsb_pid', 'ycsb_start_ticks', 'wrapper_pid')
QUALIFIED_SPLINTER_LIBRARIES = (
    splinter.LIBRARY_SHA,
    '67134a4cdb90431bc5a703d5cf752948ed095ed508c7483d54b9b350fb0b8a1e',
)


def bind_predecessor(prior):
    support.require(prior.resolve() == prior and prior.name == 'mixed', 'wrong predecessor path')
    parent = prior.parent.parent
    config = json.loads((parent / 'campaign.json').read_text())
    status = support.fields(prior / 'tracked-service.status')
    unit = 'axiom-ycsb-eval-splinter-mixed-' + config['tag'] + '-mixed.service'
    support.require(config['root'] == str(parent) and config['binary_sha256'] == splinter.BINARY_SHA and
        config['library_sha256'] in QUALIFIED_SPLINTER_LIBRARIES and status.get('unit') == unit and
        status.get('result_dir') == str(prior) and status.get('workload_letter') == 'M1' and
        status.get('records') == '5000000000' and status.get('operations') == '1000000000' and
        status.get('state') in ('RUNNING', 'EXITED') and status.get('exit', '0') == '0',
        'wrong/incomplete Splinter predecessor')
    support.require(all(status.get(k) for k in IDENTITY_KEYS) and
        all(status[k].isdigit() for k in IDENTITY_KEYS[3:]), 'missing exact predecessor identities')
    return dict(prior=str(prior), prior_campaign_sha256=support.digest(parent / 'campaign.json'),
                prior_library_sha256=config['library_sha256'],
                prior_identity={k: status[k] for k in IDENTITY_KEYS})


def wait_for_predecessor(root, config):
    prior = pathlib.Path(config['prior'])
    support.require(config['prior_library_sha256'] in QUALIFIED_SPLINTER_LIBRARIES,
                    'unqualified predecessor library')
    support.require(support.digest(prior.parent.parent / 'campaign.json') ==
                    config['prior_campaign_sha256'], 'predecessor campaign changed')
    identity = config['prior_identity']
    while True:
        status = support.fields(prior / 'tracked-service.status')
        support.require(all(status.get(k) == v for k, v in identity.items()),
                        'predecessor process identity changed')
        support.require(status.get('state') in ('RUNNING', 'EXITED') and
                        status.get('exit', '0') == '0', 'predecessor failed/stopped')
        live = support.live(identity['unit'])
        support.require(live['MainPID'] in ('0', identity['service_pid']), 'predecessor service replaced')
        if live == {'MainPID': '0', 'ActiveState': 'inactive'}:
            support.require(status['state'] == 'EXITED', 'predecessor vanished')
            break
        support.publish(root, 'WAITING_FOR_SPLINTER', completed={}, prior=str(prior))
        time.sleep(10)
    splinter.verify_completed(prior, identity['unit'], 5000000000, 1000000000,
                              expected_library_sha=config['prior_library_sha256'])
    return prior


def verify_completed(result, unit, records, operations):
    support.require(result.resolve() == result and result.is_dir(), 'aliased Rocks result')
    status = support.fields(result / 'tracked-service.status')
    expected = dict(unit=unit, result_dir=str(result), state='EXITED', exit='0', validation='PASS',
                    engine='rocks', workload_letter='M1', records=str(records), operations=str(operations))
    support.require(all(status.get(k) == v for k, v in expected.items()), 'wrong/incomplete Rocks result')
    support.require(support.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'Rocks arm active')
    support.require(all(status.get(k, '').isdigit() and not pathlib.Path('/proc', status[k]).exists()
        for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'Rocks process remains')
    support.require(all(status.get(k, '').isdigit() for k in ('service_start_ticks', 'ycsb_start_ticks')),
                    'missing Rocks start ticks')
    for name in ('manifest.sha256', 'completed-results.sha256'):
        support.command('sha256sum', '--check', '--quiet', name, cwd=result)
    summary = json.loads((result / 'summary.json').read_text())
    support.require(summary['validation'] == 'PASS' and summary['engine'] == 'rocks' and
        summary['workload'] == 'M1' and summary['records'] == records and
        summary['transactions'] == operations and summary['wal_enabled'] is False and
        summary['cache_capacity_bytes'] == 65536 and
        sum(summary['mixed_logical_counts'].values()) == operations, 'wrong Rocks contract')
    support.require(support.digest(result / 'ycsb') == BINARY_SHA, 'Rocks binary changed')
    return summary


def prepare(prior):
    predecessor = bind_predecessor(prior)
    support.require(shutil.disk_usage('/home/ubuntu').free >= 1024 * 2**20, 'root headroom')
    for manifest in ('manifest.sha256', 'completed-results.sha256'):
        support.command('sha256sum', '--check', '--quiet', manifest, cwd=BASE_RUN)
    support.require(support.digest(BASE_RUN / 'ycsb') == BINARY_SHA, 'qualified binary changed')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-eval-rocks-mixed.20260923.', dir='/home/ubuntu'))
    for directory in ('runs', 'bin', 'provenance'):
        (root / directory).mkdir()
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-rocks-mixed-' + tag + '.service'
    os.link(BASE_RUN / 'ycsb', root / 'bin/rocks-ycsb')
    for name in ('storage_pool_ycsb.properties', 'sample_process_rss.sh', 'sample_process_system_io.sh'):
        shutil.copy2(BASE / name, root / name)
    for name in ('rocks_mixed_campaign.py', 'test_rocks_mixed_campaign.py', 'competitor_profiles.py',
                 'test_competitor_profiles.py', 'static_campaign.py', 'splinter_mixed_campaign.py',
                 'validate.py', 'competitor-decision-record.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(pathlib.Path(support.__file__), root / 'bcd_campaign.py')
    shutil.copy2(HERE.parents[2] / 'bench/stop_tracked_ycsb_run.sh', root / 'stop_tracked_ycsb_run.sh')
    shutil.copy2(BASE_RUN / 'runner.sh', root / 'provenance/qualified-runner.txt')
    (root / 'runner.sh').write_text(competitor_profiles.rocks_runner((BASE_RUN / 'runner.sh').read_text(), root))
    # Copy the already qualified expectation-based mixed progress parser; never
    # relabel its mid-run estimate as exact logical transaction accounting.
    shutil.copy2(prior / 'progress.py', root / 'progress.py')
    support.freeze(root, 'provenance/binaries.sha256', [root / 'bin/rocks-ycsb'])
    support.command('bash', '-n', str(root / 'runner.sh'))
    for script, args in (('test_rocks_mixed_campaign.py', []), ('test_competitor_profiles.py', []),
                         ('validate.py', ['--self-test'])):
        checked = subprocess.run([sys.executable, '-B', str(root / script), *args], text=True, capture_output=True)
        (root / (script + '.tests.log')).write_text(checked.stdout + checked.stderr)
        support.require(checked.returncode == 0, 'frozen gates failed: ' + checked.stderr)
    config = dict(root=str(root), unit=unit, tag=tag, **predecessor,
        arms=ARMS, binary_sha256=BINARY_SHA, no_engine_changes=True, no_stop_request=True,
        authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        authorization='Comprehensive evaluation: missing qualified Rocks mixed workload after Splinter.',
        no_database_deletion=True, storage_required_bytes=SPACE_REQUIRED)
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.rglob('*') if p.is_file()])
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(root / 'rocks_mixed_campaign.py'), '--run'], check=True)
    print(json.dumps(dict(root=str(root), unit=unit, state='WAITING_FOR_SPLINTER'), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    support.require(config['root'] == str(root) and config['binary_sha256'] == BINARY_SHA and
                    config['arms'] == {k: list(v) for k, v in ARMS.items()}, 'wrong Rocks campaign')
    support.require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    support.require(not (root / 'campaign-status.json').exists(), 'no automatic restart')
    support.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    completed, active = {}, {}
    try:
        prior = wait_for_predecessor(root, config)
        support.freeze(root, 'predecessor-results.sha256', [prior / name for name in
            ('tracked-service.status', 'manifest.sha256', 'completed-results.sha256', 'summary.json')])
        for name, (records, operations) in ARMS.items():
            support.require(shutil.disk_usage(root).free >= 1024 * 2**20, 'root headroom')
            while shutil.disk_usage('/mnt/nvme1').free < SPACE_REQUIRED:
                support.publish(root, 'WAITING_FOR_STORAGE_READY', completed=completed,
                    next_arm=name, required_free_bytes=SPACE_REQUIRED,
                    note='No deletion authority in coordinator; retire verified inactive DB separately.')
                time.sleep(10)
            support.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
            support.publish(root, 'LAUNCHING', completed=completed, active_arm=name)
            output = support.command('bash', str(root / 'runner.sh'), '--launch', 'rocks', 'M1',
                                     str(operations), '-', str(records), cwd=root)
            info = dict(line.split('=', 1) for line in output.splitlines() if '=' in line)
            result, unit = pathlib.Path(info['result_dir']), info['unit']
            support.require(result.parent == root / 'runs' and result.resolve() == result and
                            unit.startswith('axiom-ycsb-eval-rocks-mixed-'), 'unexpected launched arm')
            active = dict(active_arm=name, result_dir=str(result), unit=unit)
            while support.live(unit)['ActiveState'] in ('active', 'activating', 'deactivating'):
                support.publish(root, 'RUNNING', completed=completed, **active)
                time.sleep(10)
            summary = verify_completed(result, unit, records, operations)
            completed[name] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                resources=summary['whole_process_resources'], mixed_logical_counts=summary['mixed_logical_counts'])
            if name == 'qualify-mixed':
                qualification = root / 'qualification'
                qualification.mkdir()
                os.link(result / 'summary.json', qualification / 'summary.json')
                support.freeze(root, 'qualification/results.sha256', [qualification / 'summary.json'])
        support.publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        support.publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--launch-after-splinter', type=pathlib.Path)
    action.add_argument('--run', action='store_true')
    args = parser.parse_args()
    run() if args.run else prepare(args.launch_after_splinter.resolve())
