#!/usr/bin/env python3
"""Guarded successor: fresh5B10/50% missing-Get curves on three engines."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import missing_inputs as settings
import build_missing as build
import qualify_missing

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
OWN = ('missing_campaign.py', 'missing_inputs.py', 'build_missing.py', 'qualify_missing.py',
       'build_variable.py', 'build_frontier.py', 'rocks_cache_config.py', 'test_missing_gets.cc',
       'test_missing_native.cc', 'test_missing_tools.py', 'test_missing_runner.py', 'MISSING-GETS.md',
       'test_value_lengths.cc', 'test_value_metrics.cc', 'test_variable_native.cc')


def child_path(root, percent):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / f'miss{percent}.miss{percent}-{tag}'


def freeze_packet(root):
    for name in c.SUPPORT: shutil.copy2(c.TOOLS / name, root / name)
    for name in c.OWN: shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    for name in OWN: shutil.copy2(HERE / name, root / name)
    for name in ('test_offered_driver.cc', 'test_offered_output.py'):
        shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    shutil.copy2(c.TOOLS / 'test_phase_output.py', root / 'test_phase_output.py')
    (root / 'missing-source').mkdir()
    for name in build.common.SOURCE_FILES:
        shutil.copy2(build.common.prior.support.CORE / 'core' / name, root / 'missing-source' / name)
    old = json.loads((build.common.prior.PRIOR / 'build-result.json').read_text())
    objects = set()
    for item in json.loads((build.common.prior.PRIOR / 'commands.json').read_text()):
        if item['label'] in ('link-axiom', 'link-rocks', 'link-splinter'):
            objects.update(pathlib.Path(a) for a in item['argv'] if a.startswith('/') and a.endswith('.o')
                and a not in old['common_objects'] and pathlib.Path(a).name != 'ycsbc.o')
    assert {p.name for p in objects} == {'axiom-axiom_db.o', 'axiom-memory_ledger.o',
                                       'rocks-adapter.o', 'splinter-adapter.o'}
    c.save(root / 'adapter-inputs.json', {str(p): build.common.prior.support.digest(p) for p in sorted(objects)})
    (root / 'helpers').mkdir()
    for name in c.base.SUPPORT:
        shutil.copy2(c.base.F_ROOT / 'runs/F-on' / name, root / 'helpers' / name)
    for percent in settings.PERCENTAGES:
        child = child_path(root, percent); (child / 'runs').mkdir(parents=True)
        for name in (*c.SUPPORT, *c.OWN): os.link(root / name, child / name)
        os.link(root / 'offered_progress.py', child / 'phase_progress.py')
        os.link(root / 'MISSING-GETS.md', child / 'TRANSITIONS.md')
        c.save(child / 'profile.json', dict(missing_get_percent=percent, profile='C', rates=c.GRIDS['C'],
            records=5000000000, seed=c.SEED, workers=96, load_workers=16, parent=str(root)))
        c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        c.base.publish(root, 'WAITING_FOR_SCAN_FRONTIER', predecessor=str(build.PREDECESSOR),
                       no_device_lock=True, no_benchmark_started=True)
        while True:
            state = json.loads((build.PREDECESSOR / 'status.json').read_text())
            if state['state'] == 'HALTED': raise RuntimeError('scan predecessor halted; no skipped gate or retry')
            if state['state'] == 'SCAN_CACHE_FRONTIER_COMPLETE': break
            time.sleep(30)
        predecessors = build.predecessor_complete()
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        previous = pathlib.Path(predecessors[-1]['root'])
        last_rocks = pathlib.Path(next(r['root'] for r in reversed(predecessors) if r['arm'] == 'rocks'))
        bundle = pathlib.Path('/home/ubuntu') / ('axiom-missing-build.' + root.name.rsplit('.', 1)[1])
        c.base.publish(root, 'BUILDING_COMMON_DRIVER', predecessor=str(previous))
        build.build(bundle)
        c.base.publish(root, 'QUALIFYING_MISSING_GETS', build=str(bundle))
        qualify_missing.qualify(bundle)
        assert shutil.disk_usage(root).free >= 1574 * 2**20, 'missing queue evidence headroom'
        reports = []
        for percent in settings.PERCENTAGES:
            child = child_path(root, percent); settings.configure(child, percent)
            hashes = []
            for arm in c.ORDER:
                c.base.completed(previous)
                if arm == 'rocks':
                    c.reclaim.OLD = last_rocks
                    c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                    c.reclaim.main(child / 'retired-rocks-scratch.json')
                    assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
                result, identity = c.base.launch_arm(child, bundle, arm, previous, support_root=root / 'helpers')
                c.base.publish(root, 'RUNNING', percent=percent, profile='C', arm=arm, active=identity)
                c.base.wait_inactive(result, identity['unit'])
                c.base.publish(root, 'REPORTING', percent=percent, profile='C', arm=arm, result=str(result))
                report = c.report_offered.report(result, arm)
                assert report['config']['missing_get_percent'] == percent
                assert all(p['generator_qualified'] for p in report['phases'])
                hashes.append(report['complete']['offered_stream_hash'])
                assert len(set(hashes)) == 1, 'offered missing stream changed across engines'
                c.base.freeze(result, 'offered-analysis.sha256',
                              [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                reports.append(dict(missing_get_percent=percent, profile='C', **report))
                previous = result
                if arm == 'rocks': last_rocks = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'MISSING_GET_SLICE_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='same-width absence; key-length/prefixes; MixGraph; scan sensitivity; aging; correctness; repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'missing-launch.json'
    assert not marker.exists(), 'already submitted; no duplicate successor'
    assert json.loads((build.PREDECESSOR / 'status.json').read_text())['state'] != 'HALTED'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-missing-gets.20260926.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-missing-gets-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(build.PREDECESSOR),
        percentages=settings.PERCENTAGES, rates=c.GRIDS['C'], order=c.ORDER, workers=96, load_workers=16,
        authorization='comprehensive evaluation Stage4 and continuation2026-09-26',
        no_stop_request=True, parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    for name in ('test_missing_tools.py', 'test_missing_runner.py', 'test_offered_tools.py'):
        with (root / (name + '.log')).open('x') as out:
            subprocess.run([sys.executable, '-B', root / name], stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'missing_campaign.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = p.parse_args()
    launch() if args.launch else continue_campaign(args.resume.resolve())
