#!/usr/bin/env python3
"""Identity-bound watchdog takeover; never launch/restart or retire a database.

The old controller and benchmark are independent systemd cgroups. Start this
guard first, then use the tracked stop helper on the OLD CONTROLLER ONLY.
Original frozen inputs stay unchanged. Completion validation is separate.
"""
import argparse
import datetime
import json
import os
import pathlib
import re
import shutil
import subprocess
import time

import campaign_bftree as campaign
from run_bftree import digest, put_json, require, stamp, status, ticks
from validate_bftree import HEADROOM_MEMORY_PROFILE, HIGH_MEMORY_PROFILE, MEMORY_PROFILES


def validate_receipt(receipt, root, plan, spec, tracked):
    require(receipt['scope'] == 'watchdog_only_no_native_restart_or_deletion', 'override scope')
    require(receipt['root'] == str(root) and receipt['arm'] == str(root / 'runs/A'), 'override root')
    require(receipt['requested_utc'] >= tracked['started_utc'], 'override predates native launch')
    require(receipt['memory_profile'] == HEADROOM_MEMORY_PROFILE and
            receipt['rss_limit_bytes'] == MEMORY_PROFILES[HEADROOM_MEMORY_PROFILE][1], 'override ceiling')
    require(plan['order'] == ['A'] and spec['workload'] == 'A' and
            plan['memory_profile'] == HIGH_MEMORY_PROFILE and spec['memory_profile'] == HIGH_MEMORY_PROFILE and
            plan['buffer_bytes'] == spec['buffer_bytes'] == 64 * 1024**3 and
            spec['wal_enabled'] is False, 'wrong buffer/workload policy')
    require(plan['rss_limit_bytes'] == spec['rss_limit_bytes'] == receipt['original_rss_limit_bytes'],
            'original ceiling mismatch')
    require(tracked['unit'] == spec['unit'] == receipt['arm_unit'] and
            tracked['started_utc'] == receipt['arm_started_utc'], 'override arm identity')
    for name in ('service', 'ycsb', 'wrapper'):
        for suffix in ('pid', 'start_ticks'):
            field = name + '_' + suffix
            require(str(receipt[field]) == tracked[field], 'override process identity: ' + field)
    require(receipt['old_controller_unit'] == plan['unit'] and
            receipt['watchdog_unit'] == 'axiom-ycsb-native-calibration-bftree-watch80-' + plan['tag'] + '.service',
            'override controller identity')


def check_initial(root, receipt):
    arm = root / 'runs/A'
    campaign.verify_hashes(root, 'campaign-inputs.sha256')
    campaign.verify_hashes(arm, 'input.sha256')
    plan = json.loads((root / 'campaign.json').read_text())
    spec = json.loads((arm / 'spec.json').read_text())
    tracked = campaign.fields(arm / 'tracked-service.status')
    campaign.validate_plan(plan)
    validate_receipt(receipt, root, plan, spec, tracked)
    require(digest(root / 'campaign.json') == receipt['campaign_sha256'] and
            digest(arm / 'spec.json') == receipt['spec_sha256'], 'override input binding')
    require(tracked['state'] == 'RUNNING' and campaign.live(spec['unit']) ==
            {'MainPID': tracked['service_pid'], 'ActiveState': 'active'}, 'native arm not active')
    for name in ('service', 'ycsb', 'wrapper'):
        require(campaign.same_process(tracked[name + '_pid'], tracked[name + '_start_ticks']),
                'native process changed: ' + name)
    return arm, plan, spec, tracked


def prepare(root):
    require(root == pathlib.Path('/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf'),
            'authorization applies only to cvdblfnf')
    arm = root / 'runs/A'
    plan = json.loads((root / 'campaign.json').read_text())
    spec = json.loads((arm / 'spec.json').read_text())
    tracked = campaign.fields(arm / 'tracked-service.status')
    prior = campaign.fields(root / 'tracked-service.status')
    require(prior['service_pid'] == '134597' and prior['service_start_ticks'] == '43756856' and
            campaign.same_process(134597, '43756856'), 'old controller changed')
    require(tracked['service_pid'] == '134604' and tracked['service_start_ticks'] == '43756866' and
            tracked['ycsb_pid'] == '134612' and tracked['ycsb_start_ticks'] == '43756876',
            'authorized benchmark replaced')
    receipt = dict(scope='watchdog_only_no_native_restart_or_deletion',
        requested_utc='2026-09-21T22:17:24Z', prepared_utc=stamp(), root=str(root), arm=str(arm),
        authorization='User: yes, give it more watchdog headroom please - do not kill this run because it exceeded 67gib',
        original_rss_limit_bytes=plan['rss_limit_bytes'], rss_limit_bytes=80 * 1024**3,
        memory_profile=HEADROOM_MEMORY_PROFILE, native_buffer_bytes=64 * 1024**3,
        arm_unit=spec['unit'], arm_started_utc=tracked['started_utc'],
        old_controller_unit=prior['unit'], old_controller_pid=134597, old_controller_start_ticks='43756856',
        old_controller_status=str(root / 'tracked-service.status'),
        watchdog_unit='axiom-ycsb-native-calibration-bftree-watch80-cvdblfnf.service',
        campaign_sha256=digest(root / 'campaign.json'), spec_sha256=digest(arm / 'spec.json'),
        **{name + '_' + suffix: tracked[name + '_' + suffix]
           for name in ('service', 'ycsb', 'wrapper') for suffix in ('pid', 'start_ticks')})
    check_initial(root, receipt)
    here = root / 'watchdog80g'
    here.mkdir()
    source = pathlib.Path(__file__).resolve().parent
    for name in ('watchdog_headroom_bftree.py', 'campaign_bftree.py', 'run_bftree.py', 'validate_bftree.py'):
        shutil.copy2(source / name, here / name)
    put_json(here / 'authorization.json', receipt)
    campaign.hashes(here, 'watchdog-inputs.sha256', sorted(here.iterdir()))
    launch = campaign.service_command(receipt['watchdog_unit'], here,
        [here / 'watchdog_headroom_bftree.py', 'monitor', root, here / 'authorization.json'], campaign.TIMEOUT)
    put_json(here / 'launch.json', dict(argv=launch))
    subprocess.run(launch, check=True)
    print(json.dumps(dict(root=str(here), unit=receipt['watchdog_unit'], native_pid=tracked['ycsb_pid'])))


def monitor(root, receipt_path):
    receipt = json.loads(receipt_path.read_text())
    arm, plan, spec, tracked = check_initial(root, receipt)
    here = pathlib.Path(__file__).resolve().parent
    require(here == root / 'watchdog80g' and campaign.live(receipt['watchdog_unit']) ==
            {'MainPID': str(os.getpid()), 'ActiveState': 'active'}, 'watchdog ownership')
    campaign.verify_hashes(here, 'watchdog-inputs.sha256')
    status(here, state='RUNNING', unit=receipt['watchdog_unit'], service_scope='system', result_dir=here,
           service_pid=os.getpid(), service_start_ticks=ticks(os.getpid()), started_utc=stamp(),
           arm=str(arm), rss_limit_bytes=receipt['rss_limit_bytes'], native_buffer_bytes=spec['buffer_bytes'])
    started = datetime.datetime.fromisoformat(tracked['started_utc'].replace('Z', '+00:00')).timestamp()
    next_report = 0
    put_json(here / 'READY.json', dict(ready_utc=stamp(), pid=os.getpid(), start_ticks=ticks(os.getpid()),
        unit=receipt['watchdog_unit'], arm=str(arm), native_pid=tracked['ycsb_pid'],
        rss_limit_bytes=receipt['rss_limit_bytes'], native_buffer_bytes=spec['buffer_bytes']))
    while True:
        live = campaign.live(spec['unit'])
        current = campaign.fields(arm / 'tracked-service.status')
        validate_receipt(receipt, root, plan, spec, current)
        if live['MainPID'] == '0' and live['ActiveState'] in ('inactive', 'failed'):
            for name in ('service', 'ycsb', 'wrapper'):
                require(not campaign.same_process(tracked[name + '_pid'], tracked[name + '_start_ticks']),
                        'arm inactive with original process still alive')
            # The frozen worker may reject only its superseded RSS ceiling after
            # normal native completion. Never call that a database failure or
            # silently pass it: full post-run validation must apply the receipt.
            campaign.publish(here, 'COMPLETE_REQUIRES_VALIDATION', arm=str(arm), tracked=current,
                             authorization=str(receipt_path), rss_limit_bytes=receipt['rss_limit_bytes'])
            status(here, state='EXITED', exit=0, validation='PENDING', finished_utc=stamp())
            return
        require(live == {'MainPID': tracked['service_pid'], 'ActiveState': 'active'}, 'arm ownership changed')
        observations = dict(disk_free_bytes=shutil.disk_usage('/mnt/nvme1').free,
                            root_free_bytes=shutil.disk_usage(root).free)
        if campaign.same_process(tracked['ycsb_pid'], tracked['ycsb_start_ticks']):
            try:
                values = dict(re.findall(r'^(VmHWM|VmRSS|VmSwap):\s+([0-9]+)',
                    pathlib.Path('/proc', tracked['ycsb_pid'], 'status').read_text(), re.M))
            except (FileNotFoundError, ProcessLookupError):
                values = {}
            observations.update({k: int(v) * 1024 for k, v in values.items()})
        reason = campaign.budget_problem(observations.get('VmHWM', 0), observations.get('VmSwap', 0),
            observations['disk_free_bytes'], observations['root_free_bytes'], receipt['rss_limit_bytes'])
        trigger = arm / 'guard-trigger.json'
        if trigger.exists():
            reason = 'native observer/runner failure: ' + json.loads(trigger.read_text())['reason']
        if time.time() - started > campaign.TIMEOUT:
            reason = 'original seven-day per-arm deadline exceeded'
        if reason:
            campaign.publish(here, 'SAFETY_STOP', reason=reason, observations=observations)
            campaign.stop_arm(arm, spec, current, reason, observations)
        if time.monotonic() >= next_report:
            campaign.publish(here, 'RUNNING', arm=str(arm), active_unit=spec['unit'],
                active_service_pid=tracked['service_pid'], native_pid=tracked['ycsb_pid'],
                native_buffer_bytes=spec['buffer_bytes'], rss_limit_bytes=receipt['rss_limit_bytes'],
                authorization=str(receipt_path), observations=observations)
            next_report = time.monotonic() + 5
        time.sleep(1)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('prepare', 'monitor'))
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('receipt', nargs='?', type=pathlib.Path)
    args = parser.parse_args()
    if args.action == 'prepare':
        prepare(args.root.resolve())
    else:
        require(args.receipt is not None, 'authorization receipt required')
        monitor(args.root.resolve(), args.receipt.resolve())
