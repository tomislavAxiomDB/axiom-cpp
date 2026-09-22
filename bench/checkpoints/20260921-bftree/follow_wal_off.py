#!/usr/bin/env python3
"""Serial WAL-off follow-ups, gated on exact successful Bf-Tree completion.

No automatic retries, benchmark stops, or file-payload deletions. A failed
predecessor or unavailable space ends the queue and preserves its evidence.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import time

SOURCE = pathlib.Path(__file__).resolve().parent
REPO = pathlib.Path('/home/ubuntu/axiom-main')
BF = pathlib.Path('/home/ubuntu/axiom-bftree-5b.20260921.mgp3eryx')
AXIOM = pathlib.Path('/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3')


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def run(argv, cwd=None):
    result = subprocess.run(list(map(str, argv)), cwd=cwd, capture_output=True, text=True)
    require(result.returncode == 0, f'failed {argv!r}\n{result.stdout[-3000:]}\n{result.stderr[-3000:]}')
    return result.stdout.strip()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def checked_order(plan):
    order = plan['order']
    require(order in (['axiom', 'splinter', 'rocks'], ['axiom', 'rocks', 'splinter']),
            'unrequested engine order')
    return order


def live(unit, system=False):
    return dict(line.split('=', 1) for line in run(
        ['systemctl', *([] if system else ['--user']), 'show', unit,
         '-p', 'MainPID', '-p', 'ActiveState']).splitlines())


def publish(root, state, **details):
    path = root / 'campaign-status.json.tmp'
    path.write_text(json.dumps(dict(state=state, updated_utc=utc(), controller_pid=os.getpid(),
                                    **details), indent=2) + '\n')
    path.replace(root / 'campaign-status.json')


def checked_success(root, unit, engine):
    status = fields(root / 'tracked-service.status')
    require(status.get('unit') == unit and status.get('state') == 'EXITED' and
            status.get('exit') == '0' and status.get('validation') == 'PASS', 'unvalidated child')
    require(live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'child service not released')
    for name in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        require(status.get(name, '').isdigit() and not pathlib.Path('/proc', status[name]).exists(),
                'child process still present')
    if engine != 'rocks':
        require(status.get('permission_restore') == 'PASS', 'raw permissions not restored')
    run(['sha256sum', '-c', 'completed-results.sha256'], cwd=root)
    summary = json.loads((root / 'summary.json').read_text())
    require(summary.get('validation') == 'PASS' and summary.get('wal_enabled') is False and
            summary.get('records') == 5000000000 and summary.get('transactions') == 1000000000 and
            summary.get('workload') == 'A' and summary.get('engine') == engine,
            'child score/durability mismatch')
    require(summary['cache_capacity_bytes'] == (6442450944 if engine == 'splinter' else 65536),
            'child cache tier changed')
    return summary


def wait_child(root, result, unit, engine, completed):
    while True:
        state = live(unit)
        if state['ActiveState'] not in ('active', 'activating', 'deactivating'):
            return checked_success(result, unit, engine)
        publish(root, 'RUNNING', active_engine=engine, active_root=str(result), unit=unit,
                completed=completed)
        time.sleep(15)


def wait_bf(root, plan):
    if plan.get('bf_result'):
        return wait_bf_headroom(root, plan)
    predecessor = pathlib.Path(plan.get('bf_root', str(BF)))
    arm = predecessor / 'runs/A'
    while True:
        status = fields(arm / 'tracked-service.status')
        require(all(status.get(k) == v for k, v in plan['bf_identity'].items()),
                'Bf-Tree predecessor replaced; this queue cannot follow a different run')
        current = live(status['unit'], system=True)
        if current['ActiveState'] not in ('active', 'activating', 'deactivating'):
            require(current == {'MainPID': '0', 'ActiveState': 'inactive'} and
                    status.get('state') == 'EXITED' and status.get('exit') == '0' and
                    status.get('validation') == 'PASS', 'Bf-Tree did not complete successfully')
            break
        publish(root, 'WAITING_FOR_BFTREE', active_root=str(arm), unit=status['unit'])
        time.sleep(15)
    run(['sha256sum', '-c', 'completed-results.sha256'], cwd=arm)
    result = json.loads((arm / 'WORKLOAD-VALIDATION.json').read_text())
    require(result.get('validation') == 'PASS' and result.get('wal_enabled') is False and
            result.get('scope') == '5B_WORKLOAD' and result.get('records') == 5000000000 and
            result.get('transactions') == 1000000000 and result.get('workload') == 'A' and
            result.get('logical_pair_bytes') == 142,
            'Bf-Tree is not a valid WAL-off score')
    while live(plan['bf_controller_unit'], system=True)['ActiveState'] in ('active', 'activating', 'deactivating'):
        time.sleep(5)
    require(json.loads((predecessor / 'campaign-status.json').read_text())['state'] == 'COMPLETE',
            'Bf-Tree campaign not complete')


def wait_bf_headroom(root, plan):
    """Accept only the exact separately authorized, fully validated native run.

    The frozen old worker may fail its superseded RSS check AFTER native exit0.
    This is not general permission to accept a failed benchmark. Original
    identities, immutable specifications, native exit, finalizer and full score
    validation remain mandatory. No stop or payload deletion is performed.
    """
    predecessor = pathlib.Path(plan['bf_root'])
    arm = predecessor / 'runs/A'
    bundle = pathlib.Path(plan['bf_result'])
    require(bundle == predecessor / 'rss80-result' and bundle.resolve() == bundle,
            'wrong headroom validation bundle')
    require(digest(bundle / 'authorization.json') == plan['bf_authorization_sha256'],
            'RSS authorization changed')
    receipt = json.loads((bundle / 'authorization.json').read_text())
    require(receipt['root'] == str(predecessor) and receipt['arm'] == str(arm) and
            receipt['native_buffer_bytes'] == 64 * 1024**3 and
            receipt['rss_limit_bytes'] == 80 * 1024**3 and
            receipt['arm_unit'] == plan['bf_identity']['unit'] and
            all(receipt[k] == plan['bf_identity'][k] for k in
                ('service_pid', 'service_start_ticks', 'ycsb_pid', 'ycsb_start_ticks')),
            'RSS authorization/run mismatch')
    require(digest(predecessor / 'campaign.json') == receipt['campaign_sha256'] and
            digest(arm / 'spec.json') == receipt['spec_sha256'], 'original run inputs changed')
    while True:
        tracked = fields(arm / 'tracked-service.status')
        final = fields(bundle / 'tracked-service.status')
        require(all(tracked.get(k) == v for k, v in plan['bf_identity'].items()),
                'Bf-Tree predecessor replaced')
        require(all(final.get(k) == v for k, v in plan['bf_finalizer_identity'].items()),
                'Bf-Tree finalizer replaced')
        native_live = live(tracked['unit'], system=True)
        final_live = live(final['unit'], system=True)
        if native_live['ActiveState'] in ('active', 'activating', 'deactivating'):
            require(native_live['MainPID'] == tracked['service_pid'] and
                    final_live == {'MainPID': final['service_pid'], 'ActiveState': 'active'},
                    'native/finalizer ownership changed')
        else:
            require(native_live['MainPID'] == '0' and
                    native_live['ActiveState'] in ('inactive', 'failed') and
                    tracked.get('native_exit') == '0', 'native did not finish successfully')
            require((tracked.get('state') == 'FAILED' and tracked.get('error') ==
                     "RuntimeError('process RSS/HWM exceeded budget')") or
                    (tracked.get('state') == 'EXITED' and tracked.get('exit') == '0' and
                     tracked.get('validation') == 'PASS'), 'non-RSS predecessor failure')
            if final_live['ActiveState'] not in ('active', 'activating', 'deactivating'):
                require(final_live == {'MainPID': '0', 'ActiveState': 'inactive'} and
                        final.get('state') == 'EXITED' and final.get('exit') == '0' and
                        final.get('validation') == 'PASS', 'headroom finalization failed')
                break
            require(final_live['MainPID'] == final['service_pid'], 'finalizer ownership changed')
        publish(root, 'WAITING_FOR_BFTREE', active_root=str(arm), validation_root=str(bundle),
                unit=tracked['unit'])
        time.sleep(15)
    for name in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        require(not pathlib.Path('/proc', receipt[name]).exists(), 'predecessor process still present')
    run(['sha256sum', '-c', 'completed-results.sha256'], cwd=bundle)
    result = json.loads((bundle / 'WORKLOAD-VALIDATION.json').read_text())
    require(all(result.get(k) == v for k, v in dict(validation='PASS', scope='5B_WORKLOAD',
            engine='bftree', wal_enabled=False, records=5000000000, transactions=1000000000,
            workload='A', logical_pair_bytes=142, buffer_bytes=64 * 1024**3,
            rss_limit_bytes=80 * 1024**3, memory_profile='buffer64g_rss80g_20260921').items()),
            'headroom score/counts/memory/durability mismatch')
    require(json.loads((bundle / 'campaign-status.json').read_text())['state'] == 'COMPLETE',
            'headroom result incomplete')
    # Re-run the frozen full validator, not a reduced successor-only check.
    run(['python3', bundle / 'validate_bftree.py', bundle])
    while live(receipt['watchdog_unit'], system=True)['ActiveState'] in ('active', 'activating', 'deactivating'):
        time.sleep(5)
    require(json.loads((predecessor / 'watchdog80g/campaign-status.json').read_text())['state'] ==
            'COMPLETE_REQUIRES_VALIDATION', 'headroom guard did not finish normally')


def checked_build(root):
    run(['sha256sum', '-c', 'input.sha256'], cwd=root)
    run(['sha256sum', '-c', 'output.sha256'], cwd=root)
    result = json.loads((root / 'build-summary.json').read_text())
    require(result.get('state') == 'PASS' and result.get('root') == str(root) and
            result.get('wal_disabled_supported') is True and result.get('cache_bytes') == 65536 and
            result.get('core_rebuilt') is False and result.get('native_rebuilt') is False,
            'Rocks build is not the qualified unchanged-core/native WAL adapter')
    return root


def inside(root):
    plan = json.loads((root / 'plan.json').read_text())
    order = checked_order(plan)
    require(live(plan['unit'])['MainPID'] == str(os.getpid()), 'wrong controller service')
    require(not (root / 'campaign-status.json').exists(), 'no automatic queue retry')
    completed = {}
    with (root / 'queue.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            run(['sha256sum', '-c', 'input.sha256'], cwd=root)
            wait_bf(root, plan)
            run(['sha256sum', '-c', 'input.sha256'], cwd=root)
            if plan.get('rocks_build'):
                publish(root, 'CHECKING_ROCKS_ADAPTER', completed=completed)
                build = checked_build(pathlib.Path(plan['rocks_build']))
            else:
                publish(root, 'BUILDING_ROCKS_ADAPTER', completed=completed)
                output = run(['python3', root / 'build_rocks_wal_off.py'])
                (root / 'rocks-build-output.txt').write_text(output + '\n')
                build = checked_build(pathlib.Path(json.loads(output[output.index('{'):])['root']))
            launch = json.loads((AXIOM / 'launch.json').read_text())
            run(['sha256sum', '-c', 'input.sha256'], cwd=AXIOM)
            publish(root, 'LAUNCHING', active_engine='axiom', active_root=str(AXIOM), completed=completed)
            run(launch['argv'])
            completed['axiom'] = wait_child(root, AXIOM, launch['unit'], 'axiom', completed)
            for engine in order[1:]:
                if engine == 'splinter':
                    # Rocks does not own or modify the raw-device predecessor.
                    output = run(['python3', root / 'prepare_wal_off_splinter.py', AXIOM])
                    splinter = pathlib.Path(json.loads(output)['root'])
                    (root / 'splinter-prepared.json').write_text(output + '\n')
                    publish(root, 'QUALIFYING_SPLINTER', active_root=str(splinter), completed=completed)
                    output = run(['python3', splinter / 'qualify.py'])
                    (root / 'splinter-qualification-output.txt').write_text(output + '\n')
                    launch = json.loads((splinter / 'launch.json').read_text())
                    run(launch['argv'])
                    completed['splinter'] = wait_child(root, splinter, launch['unit'], 'splinter', completed)
                else:
                    require(shutil.disk_usage('/mnt/nvme1').free >= 1649267441664,
                            'RocksDB needs 1.5TiB free; explicit payload-retirement decision required')
                    output = run(['python3', root / 'prepare_wal_off_rocks.py', build])
                    rocks = pathlib.Path(json.loads(output)['root'])
                    (root / 'rocks-prepared.json').write_text(output + '\n')
                    launch = json.loads((rocks / 'prepared.json').read_text())
                    output = run(launch['argv'])
                    identity = dict(line.split('=', 1) for line in output.splitlines() if '=' in line)
                    result = pathlib.Path(identity['result_dir'])
                    completed['rocks'] = wait_child(root, result, identity['unit'], 'rocks', completed)
            (root / 'results.json').write_text(json.dumps(completed, indent=2) + '\n')
            publish(root, 'COMPLETE', completed=completed)
        except BaseException as error:
            publish(root, 'HALTED', completed=completed, error=str(error))
            raise


def prepare(bf_root=None, rocks_build=None, bf_result=None, order=None):
    order = checked_order(dict(order=order or ['axiom', 'splinter', 'rocks']))
    predecessor = BF if bf_root is None else bf_root.resolve()
    require(predecessor.parent == pathlib.Path('/home/ubuntu') and
            predecessor.name.startswith('axiom-bftree-5b.'), 'unowned Bf-Tree predecessor root')
    arm = predecessor / 'runs/A'
    tracked = fields(arm / 'tracked-service.status')
    require(tracked.get('state') == 'RUNNING', 'expected exact live Bf-Tree predecessor')
    require(live(tracked['unit'], system=True) ==
            {'MainPID': tracked['service_pid'], 'ActiveState': 'active'}, 'Bf-Tree service identity mismatch')
    for name in ('service', 'ycsb'):
        actual = pathlib.Path('/proc', tracked[name + '_pid'], 'stat').read_text().rsplit(') ', 1)[1].split()[19]
        require(actual == tracked[name + '_start_ticks'], 'Bf-Tree process identity changed')
    campaign = json.loads((predecessor / 'campaign.json').read_text())
    require(campaign.get('wal_enabled') is False and campaign.get('order') == ['A'] and
            campaign.get('records') == 5000000000, 'wrong Bf-Tree comparison campaign')
    if rocks_build is not None:
        rocks_build = checked_build(rocks_build.resolve())
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-wal-off-followups.20260921.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = f'axiom-ycsb-wal-off-followups-20260921-{tag}.service'
    names = ('follow_wal_off.py', 'build_rocks_wal_off.py', 'prepare_wal_off_axiom.py',
             'prepare_wal_off_rocks.py', 'prepare_wal_off_splinter.py', 'qualify_splinter_wal_off.py')
    for name in names:
        shutil.copy2(SOURCE / name, root / name)
    plan = dict(unit=unit, order=order, records=5000000000,
                operations=1000000000, wal_enabled=False, bf_root=str(predecessor), axiom_root=str(AXIOM),
                bf_identity={k: tracked[k] for k in ('unit', 'service_pid', 'service_start_ticks',
                                                    'ycsb_pid', 'ycsb_start_ticks', 'started_utc')},
                bf_controller_unit=campaign['unit'],
                prepared_utc=utc())
    if rocks_build is not None:
        plan['rocks_build'] = str(rocks_build)
    if bf_result is not None:
        require(bf_result == predecessor / 'rss80-result' and bf_result.resolve() == bf_result,
                'wrong headroom result path')
        final = fields(bf_result / 'tracked-service.status')
        require(final.get('state') == 'RUNNING' and live(final['unit'], system=True) ==
                {'MainPID': final['service_pid'], 'ActiveState': 'active'}, 'finalizer not active')
        require(pathlib.Path('/proc', final['service_pid'], 'stat').read_text().rsplit(') ', 1)[1].split()[19] ==
                final['service_start_ticks'], 'finalizer process replaced')
        plan.update(bf_result=str(bf_result), bf_authorization_sha256=digest(bf_result / 'authorization.json'),
                    bf_finalizer_identity={k: final[k] for k in
                        ('unit', 'service_pid', 'service_start_ticks', 'started_utc')})
    (root / 'plan.json').write_text(json.dumps(plan, indent=2) + '\n')
    inputs = [*(root / name for name in names), root / 'plan.json',
              REPO / 'bench/validate_ycsb_5b.py',
              REPO / 'bench/checkpoints/20260920-splinter-96-bf/validate.py',
              REPO / 'bench/checkpoints/20260920-splinter-96-bf/runner.sh',
              pathlib.Path('/home/ubuntu/axiom-cpp/third_party/YCSB-cpp/rocksdb/rocksdb_db.cc'),
              pathlib.Path('/home/ubuntu/axiom-cpp/third_party/YCSB-cpp/rocksdb/rocksdb_db.h'),
              pathlib.Path('/home/ubuntu/axiom-cpp/bench/test_rocks_microcache.cc'),
              AXIOM / 'input.sha256', AXIOM / 'launch.json']
    if rocks_build is not None:
        inputs += [rocks_build / name for name in ('input.sha256', 'output.sha256', 'build-summary.json')]
    if bf_result is not None:
        inputs += [bf_result / name for name in ('authorization.json', 'finalizer-inputs.sha256')]
    (root / 'input.sha256').write_text(run(['sha256sum', *inputs]) + '\n')
    launch = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
              '--property=Type=exec', '--property=KillMode=control-group',
              '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
              '/usr/bin/python3', str(root / 'follow_wal_off.py'), 'inside', str(root)]
    (root / 'launch.json').write_text(json.dumps(dict(argv=launch, root=str(root), unit=unit), indent=2) + '\n')
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('prepare', 'inside'))
    parser.add_argument('root', type=pathlib.Path, nargs='?')
    parser.add_argument('--bf-root', type=pathlib.Path)
    parser.add_argument('--rocks-build', type=pathlib.Path)
    parser.add_argument('--bf-result', type=pathlib.Path)
    parser.add_argument('--order', choices=('axiom-splinter-rocks', 'axiom-rocks-splinter'),
                        default='axiom-splinter-rocks')
    args = parser.parse_args()
    if args.action == 'prepare':
        prepare(args.bf_root, args.rocks_build, args.bf_result, args.order.split('-'))
    else:
        require(args.root is not None and args.root.resolve() == SOURCE, 'not a frozen private queue')
        inside(args.root)
