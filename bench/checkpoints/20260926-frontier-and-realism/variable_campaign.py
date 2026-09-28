#!/usr/bin/env python3
"""Tracked serial successor: equal-mean variable5B records on all three engines."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import variable_inputs as settings
import build_variable as build
import qualify_variable

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
OWN = ('variable_campaign.py', 'variable_inputs.py', 'build_variable.py', 'qualify_variable.py',
       'build_frontier.py', 'rocks_cache_config.py', 'test_value_lengths.cc', 'test_value_metrics.cc',
       'test_variable_native.cc', 'test_variable_values.py', 'test_variable_tools.py', 'VARIABLE-RECORDS.md')


def child_path(root, model, profile):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    short = 'uniform' if model == 'uniform-mean120' else 'tail'
    return root / f'{short}-{profile.lower()}.{short}-{profile.lower()}-{tag}'


def freeze_packet(root):
    for name in c.SUPPORT:
        shutil.copy2(c.TOOLS / name, root / name)
    for name in c.OWN:
        shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    for name in OWN:
        shutil.copy2(HERE / name, root / name)
    for name in ('test_offered_driver.cc', 'test_offered_output.py'):
        shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    shutil.copy2(c.TOOLS / 'test_phase_output.py', root / 'test_phase_output.py')
    (root / 'variable-source').mkdir()
    for name in build.SOURCE_FILES:
        shutil.copy2(build.prior.support.CORE / 'core' / name, root / 'variable-source' / name)
    old = json.loads((build.prior.PRIOR / 'build-result.json').read_text())
    objects = set()
    for item in json.loads((build.prior.PRIOR / 'commands.json').read_text()):
        if item['label'] in ('link-axiom', 'link-rocks', 'link-splinter'):
            objects.update(pathlib.Path(a) for a in item['argv']
                           if a.startswith('/') and a.endswith('.o') and a not in old['common_objects']
                           and pathlib.Path(a).name != 'ycsbc.o')
    assert {p.name for p in objects} == {'axiom-axiom_db.o', 'axiom-memory_ledger.o',
                                       'rocks-adapter.o', 'splinter-adapter.o'}
    c.save(root / 'adapter-inputs.json', {str(p): build.prior.support.digest(p) for p in sorted(objects)})
    # Default64KiB helpers suffice; copy, never edit their historical hardlinks.
    (root / 'helpers').mkdir()
    for name in c.base.SUPPORT:
        shutil.copy2(c.base.F_ROOT / 'runs/F-on' / name, root / 'helpers' / name)
    for model in settings.MODELS:
        for profile in c.GRIDS:
            child = child_path(root, model, profile); (child / 'runs').mkdir(parents=True)
            for name in (*c.SUPPORT, *c.OWN):
                os.link(root / name, child / name)
            os.link(root / 'offered_progress.py', child / 'phase_progress.py')
            os.link(root / 'VARIABLE-RECORDS.md', child / 'TRANSITIONS.md')
            c.save(child / 'profile.json', dict(model=model, profile=profile, rates=c.GRIDS[profile],
                records=5000000000, seed=c.SEED, workers=96, load_workers=16, parent=str(root)))
            c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))


def wait_for_cache(root):
    c.base.publish(root, 'WAITING_FOR_CACHE_FRONTIER', predecessor=str(build.PREDECESSOR),
                   no_device_lock=True, no_benchmark_started=True)
    while True:
        state = json.loads((build.PREDECESSOR / 'status.json').read_text())
        if state['state'] == 'HALTED':
            raise RuntimeError('cache predecessor halted; no retry or skipped validation')
        if state['state'] == 'INITIAL_CACHE_FRONTIER_COMPLETE':
            return build.predecessor_complete()
        time.sleep(30)


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        predecessors = wait_for_cache(root)
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        previous = pathlib.Path(predecessors[-1]['root'])
        last_rocks = pathlib.Path(next(r['root'] for r in reversed(predecessors) if r['arm'] == 'rocks'))
        bundle = pathlib.Path('/home/ubuntu') / ('axiom-variable-build.' + root.name.rsplit('.', 1)[1])
        c.base.publish(root, 'BUILDING_COMMON_DRIVER', predecessor=str(previous))
        build.build(bundle)
        c.base.publish(root, 'QUALIFYING_VARIABLE_RECORDS', build=str(bundle))
        qualify_variable.qualify(bundle)
        assert shutil.disk_usage(root).free >= 1924 * 2**20, 'variable queue evidence headroom'
        reports = []
        for model in settings.MODELS:
            for profile in c.GRIDS:
                child = child_path(root, model, profile)
                settings.configure(child, profile, model)
                signatures = []
                for arm in c.ORDER:
                    c.base.completed(previous)
                    if arm == 'rocks':
                        c.reclaim.OLD = last_rocks
                        c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                        c.reclaim.main(child / 'retired-rocks-scratch.json')
                        assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
                    result, identity = c.base.launch_arm(child, bundle, arm, previous, support_root=root / 'helpers')
                    c.base.publish(root, 'RUNNING', model=model, profile=profile, arm=arm, active=identity)
                    c.base.wait_inactive(result, identity['unit'])
                    c.base.publish(root, 'REPORTING', model=model, profile=profile, arm=arm, result=str(result))
                    report = c.report_offered.report(result, arm)
                    assert report['config']['value_length_model'] == model
                    assert all(p['generator_qualified'] for p in report['phases'])
                    signatures.append((report['complete']['offered_stream_hash'],
                        report['load']['slots'][0]['value_sizes']['field_lengths']['supplied']))
                    assert all(s == signatures[0] for s in signatures), 'request/load mismatch across engines'
                    c.base.freeze(result, 'offered-analysis.sha256',
                                  [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                    reports.append(dict(model=model, profile=profile, **report))
                    previous = result
                    if arm == 'rocks': last_rocks = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'VARIABLE_EQUAL_MEAN_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='larger/blob values; missing keys; scan endpoints; MixGraph; aging; correctness; repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'variable-launch.json'
    assert not marker.exists(), 'already submitted; no duplicate successor'
    assert json.loads((build.PREDECESSOR / 'status.json').read_text())['state'] != 'HALTED'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-variable-records.20260926.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-variable-records-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(build.PREDECESSOR),
        models=settings.MODELS, grids=c.GRIDS, order=c.ORDER, workers=96, load_workers=16,
        authorization='comprehensive evaluation Stage4 and continuation2026-09-26',
        no_stop_request=True, parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    for name in ('test_variable_tools.py', 'test_variable_values.py', 'test_offered_tools.py'):
        with (root / (name + '.log')).open('x') as out:
            subprocess.run([sys.executable, '-B', root / name], stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'variable_campaign.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continue_campaign(args.resume.resolve())
