#!/usr/bin/env python3
"""Tracked continuation: wait for worker sweep, qualify, then larger-cache trials."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import frontier_inputs as settings
import build_frontier as build
import qualify_frontier

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
OWN = ('frontier_campaign.py', 'frontier_inputs.py', 'build_frontier.py', 'qualify_frontier.py',
       'rocks_cache_config.py', 'test_rocks_cache_shards.cc', 'test_frontier_tools.py',
       'test_capacity_gates.py', 'DECISION.md')


def child_path(root, point, profile):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / f'{point}-{profile.lower()}.{point}-{profile.lower()}-{tag}'


def wait_for_workers(root):
    c.base.publish(root, 'WAITING_FOR_WORKER_SWEEP', predecessor=str(build.WORKERS),
                   no_device_lock=True, no_benchmark_started=True)
    while True:
        state = json.loads((build.WORKERS / 'status.json').read_text())
        if state['state'] == 'HALTED':
            raise RuntimeError('worker predecessor halted; no automatic restart or skipped gate')
        if state['state'] == 'WORKER_SWEEP_COMPLETE':
            return build.worker_completion()
        time.sleep(30)


def run_arm(root, child, bundle, point, profile, arm, previous, last_rocks):
    c.base.completed(previous)
    if arm == 'rocks':
        c.reclaim.OLD = last_rocks
        c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
        c.reclaim.main(child / 'retired-rocks-scratch.json')
        assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
    result, identity = c.base.launch_arm(child, bundle, arm, previous, support_root=root / 'helpers')
    c.base.publish(root, 'RUNNING', point=point, profile=profile, arm=arm, active=identity)
    c.base.wait_inactive(result, identity['unit'])
    c.base.publish(root, 'REPORTING', point=point, profile=profile, arm=arm, result=str(result))
    report = c.report_offered.report(result, arm)
    expected_hash = {'C': 249813661087010690, 'M1': 3052533623314549405}[profile]
    assert report['complete']['offered_stream_hash'] == expected_hash
    assert all(p['generator_qualified'] for p in report['phases'])
    c.base.freeze(result, 'offered-analysis.sha256',
                  [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
    return result, result if arm == 'rocks' else last_rocks, dict(
        point=point, profile=profile, expected_cache_bytes=settings.CACHE_BYTES[point][arm.split('-')[0]],
        target_rss_is_not_a_cap=True, **report)


def freeze_packet(root):
    for name in c.SUPPORT:
        shutil.copy2(c.TOOLS / name, root / name)
    for name in c.OWN:
        shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    for name in OWN:
        shutil.copy2(HERE / name, root / name)
    helpers = root / 'helpers'
    helpers.mkdir()
    for name in c.base.SUPPORT:
        source = c.base.F_ROOT / 'runs/F-on' / name
        if name == 'verify_full_cache.py':
            source = HERE.parent / '20260923-shared-pipeline-cache' / name
        elif name == 'verify_cache_mode.py':
            source = HERE.parent / '20260923-comprehensive-evaluation' / name
        shutil.copy2(source, helpers / name)
    for point in settings.CACHE_BYTES:
        for profile in c.GRIDS:
            child = child_path(root, point, profile)
            (child / 'runs').mkdir(parents=True)
            for name in (*c.SUPPORT, *c.OWN):
                os.link(root / name, child / name)
            os.link(root / 'offered_progress.py', child / 'phase_progress.py')
            os.link(root / 'DECISION.md', child / 'TRANSITIONS.md')
            c.save(child / 'profile.json', dict(profile=profile, rates=c.GRIDS[profile],
                point=point, cache_bytes=settings.CACHE_BYTES[point], workers=96, load_workers=16,
                records=5000000000, seed=c.SEED, parent=str(root)))
            c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        predecessors = wait_for_workers(root)
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        previous = pathlib.Path(predecessors[-1]['root'])
        last_rocks = pathlib.Path(next(r['root'] for r in reversed(predecessors) if r['arm'] == 'rocks'))
        c.base.publish(root, 'BUILDING_CACHE_ADAPTER', predecessor=str(previous))
        # A separate durable root preserves every build input, test and binary.
        bundle = pathlib.Path('/home/ubuntu') / ('axiom-frontier-build.' + root.name.rsplit('.', 1)[1])
        build.build(bundle)
        c.base.publish(root, 'QUALIFYING_CACHE_CANDIDATES', build=str(bundle))
        qualify_frontier.qualify(bundle)
        assert shutil.disk_usage(root).free >= (1024 + 900) * 2**20, 'frontier queue evidence headroom'
        reports = []
        for point in settings.CACHE_BYTES:
            for profile in c.GRIDS:
                child = child_path(root, point, profile)
                settings.configure(child, profile, point)
                for arm in c.ORDER:
                    previous, last_rocks, report = run_arm(root, child, bundle, point, profile, arm,
                                                         previous, last_rocks)
                    reports.append(report)
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'INITIAL_CACHE_FRONTIER_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='analyze achieved RSS/cache occupancy; scan endpoint; variable records; aging; correctness; repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'frontier-launch.json'
    assert not marker.exists(), 'already submitted; no duplicate successor'
    state = json.loads((build.WORKERS / 'status.json').read_text())
    assert state['state'] != 'HALTED', 'worker queue requires diagnosis first'
    # This waiting coordinator does not acquire the device lock, compile,
    # calibrate, compress, or change any active trial.
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-cache-frontier.20260926.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-cache-frontier-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(build.WORKERS),
                  cache_bytes=settings.CACHE_BYTES, grids=c.GRIDS, order=c.ORDER,
                  workers=96, load_workers=16, no_stop_request=True,
                  authorization='comprehensive evaluation Stage4; continuation2026-09-26',
                  parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    env = dict(os.environ, PYTHONPATH=str(root / 'helpers'))
    for name in ('test_frontier_tools.py', 'test_capacity_gates.py', 'test_offered_tools.py'):
        with (root / (name + '.log')).open('x') as out:
            subprocess.run([sys.executable, '-B', root / name], stdout=out,
                           stderr=subprocess.STDOUT, check=True, env=env)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'frontier_campaign.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continue_campaign(args.resume.resolve())
