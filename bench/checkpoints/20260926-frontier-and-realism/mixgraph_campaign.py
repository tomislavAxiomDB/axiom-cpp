#!/usr/bin/env python3
"""Priority successor: qualify MixGraph then fresh5B on Axiom/Rocks/Splinter."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import mixgraph_inputs as settings
import build_mixgraph as build
import qualify_mixgraph

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
OWN = ('mixgraph_campaign.py', 'mixgraph_inputs.py', 'build_mixgraph.py', 'qualify_mixgraph.py',
       'build_variable.py', 'build_frontier.py', 'rocks_cache_config.py', 'test_mixgraph_model.cc',
       'test_mixgraph_driver.cc', 'test_mixgraph_native.cc', 'test_mixgraph_output.py',
       'test_mixgraph_tools.py', 'MIXGRAPH.md', 'test_value_lengths.cc', 'test_value_metrics.cc',
       'test_variable_native.cc')


def child_path(root):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / ('mixgraph.mixgraph-' + tag)


def freeze_packet(root):
    for name in c.SUPPORT: shutil.copy2(c.TOOLS / name, root / name)
    for name in c.OWN: shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    for name in OWN: shutil.copy2(HERE / name, root / name)
    for name in ('test_offered_driver.cc', 'test_offered_output.py'):
        shutil.copy2(pathlib.Path(c.__file__).parent / name, root / name)
    shutil.copy2(c.TOOLS / 'test_phase_output.py', root / 'test_phase_output.py')
    (root / 'mixgraph-source').mkdir()
    for name in build.common.SOURCE_FILES:
        shutil.copy2(build.common.prior.support.CORE / 'core' / name, root / 'mixgraph-source' / name)
    old = json.loads((build.common.prior.PRIOR / 'build-result.json').read_text())
    objects = set()
    for item in json.loads((build.common.prior.PRIOR / 'commands.json').read_text()):
        if item['label'] in ('link-axiom', 'link-rocks', 'link-splinter'):
            objects.update(pathlib.Path(a) for a in item['argv'] if a.startswith('/') and a.endswith('.o')
                and a not in old['common_objects'] and pathlib.Path(a).name != 'ycsbc.o')
    assert {p.name for p in objects} == {'axiom-axiom_db.o', 'axiom-memory_ledger.o', 'rocks-adapter.o', 'splinter-adapter.o'}
    c.save(root / 'adapter-inputs.json', {str(p): build.common.prior.support.digest(p) for p in sorted(objects)})
    (root / 'helpers').mkdir()
    for name in c.base.SUPPORT:
        shutil.copy2(c.base.F_ROOT / 'runs/F-on' / name, root / 'helpers' / name)
    shutil.copy2(build.PRIORITY / 'result.json', root / 'priority-receipt.json')
    child = child_path(root); (child / 'runs').mkdir(parents=True)
    for name in (*c.SUPPORT, *c.OWN): os.link(root / name, child / name)
    os.link(root / 'offered_progress.py', child / 'phase_progress.py')
    os.link(root / 'MIXGRAPH.md', child / 'TRANSITIONS.md')
    c.save(child / 'profile.json', dict(profile='mixgraph-prefix', schedule=settings.SCHEDULE, rates=settings.RATES,
        records=5000000000, seed=c.SEED, workers=96, load_workers=16, parent=str(root)))
    c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        identity = c.base.check_phase_predecessor.fields(build.PREDECESSOR / 'tracked-service.status')
        c.base.publish(root, 'WAITING_FOR_CURRENT_ROCKS', predecessor=str(build.PREDECESSOR),
            no_device_lock=True, no_benchmark_started=True, deferred_other_campaigns=True)
        c.base.wait_inactive(build.PREDECESSOR, identity['unit'])
        build.predecessor_complete()
        # The retired worker coordinator will not report its last child. Preserve
        # that result here without relabeling the partial sweep as complete.
        if not (build.PREDECESSOR / 'OFFERED-RESULTS.md').exists():
            c.report_offered.report(build.PREDECESSOR, 'rocks')
            c.base.freeze(build.PREDECESSOR, 'offered-analysis.sha256',
                [build.PREDECESSOR / 'OFFERED-RESULTS.md', build.PREDECESSOR / 'offered-intervals.jsonl'])
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        bundle = pathlib.Path('/home/ubuntu') / ('axiom-mixgraph-build.' + root.name.rsplit('.', 1)[1])
        c.base.publish(root, 'BUILDING_COMMON_DRIVER', predecessor=str(build.PREDECESSOR), build=str(bundle))
        build.build(bundle)
        c.base.publish(root, 'QUALIFYING_MIXGRAPH', build=str(bundle))
        qualify_mixgraph.qualify(bundle)
        assert shutil.disk_usage(root).free >= 1474 * 2**20, 'three-arm MixGraph durable evidence headroom'
        previous = last_rocks = build.PREDECESSOR
        child = child_path(root); settings.configure(child)
        reports, hashes = [], []
        for arm in c.ORDER:
            c.base.completed(previous)
            if arm == 'rocks':
                c.reclaim.OLD = last_rocks
                c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                c.reclaim.main(child / 'retired-rocks-scratch.json')
                assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
            result, identity = c.base.launch_arm(child, bundle, arm, previous, support_root=root / 'helpers')
            c.base.publish(root, 'RUNNING', profile='mixgraph-prefix', arm=arm, active=identity)
            c.base.wait_inactive(result, identity['unit'])
            c.base.publish(root, 'REPORTING', profile='mixgraph-prefix', arm=arm, result=str(result))
            report = c.report_offered.report(result, arm)
            assert report['config']['workload_model'] == 'mixgraph-prefix'
            assert all(p['generator_qualified'] for p in report['phases']), 'generator late: not qualified engine comparison'
            hashes.append(report['complete']['offered_stream_hash'])
            assert len(set(hashes)) == 1, 'MixGraph offered stream differs across engines'
            c.base.freeze(result, 'offered-analysis.sha256', [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
            reports.append(dict(profile='mixgraph-prefix', **report))
            previous = result
            if arm == 'rocks': last_rocks = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'MIXGRAPH_INITIAL_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='analysis; deferred sensitivities; aging; correctness/durability; headline repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch(supersedes=None):
    marker = HERE / 'mixgraph-launch.json'
    if supersedes is None:
        assert not marker.exists(), 'MixGraph successor already submitted; explicit failed predecessor required'
    else:
        assert supersedes.parent == pathlib.Path('/home/ubuntu') and supersedes.name.startswith('axiom-mixgraph.20260926.')
        old = json.loads((supersedes / 'launch.json').read_text())
        assert json.loads(marker.read_text())['root'] == str(supersedes), 'not the current submission'
        assert json.loads((supersedes / 'status.json').read_text())['state'] == 'HALTED', 'only replace failed qualification'
        assert c.base.command('systemctl', '--user', 'show', old['unit'], '-p', 'MainPID', '--value').strip() == '0'
        assert not list(child_path(supersedes).joinpath('runs').iterdir()), 'cannot replace a campaign with measured arms'
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=supersedes)
    for unit in build.DEFERRED_UNITS:
        assert c.base.command('systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value').strip() == '0'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-mixgraph.20260926.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-mixgraph-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(build.PREDECESSOR), priority=str(build.PRIORITY),
        schedule=settings.SCHEDULE, rates=settings.RATES, order=c.ORDER, workers=96, load_workers=16,
        authorization='User2026-09-26 prioritizes MixGraph; preserve active run, defer sensitivity queues',
        no_stop_request=True, parent_evaluation_complete=False,
        supersedes_failed_qualification=str(supersedes) if supersedes else None)
    c.save(root / 'launch.json', config)
    for name in ('test_mixgraph_tools.py', 'test_offered_tools.py'):
        with (root / (name + '.log')).open('x') as out:
            subprocess.run([sys.executable, '-B', root / name], stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    if supersedes:
        # Retain the previous submission receipt before replacing the working
        # pointer. Frozen packets and their launch records are never edited.
        backup = HERE / ('mixgraph-launch.' + supersedes.name.rsplit('.', 1)[1] + '.json')
        os.link(marker, backup)
        replacement = HERE / ('mixgraph-launch.new-' + tag + '.json')
        c.save(replacement, config)
        os.replace(replacement, marker)
    else:
        c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'mixgraph_campaign.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    parser.add_argument('--supersedes', type=pathlib.Path, help='explicit inactive failed qualification packet; preserve it')
    args = parser.parse_args()
    assert not args.supersedes or args.launch, '--supersedes requires --launch'
    launch(args.supersedes.resolve() if args.supersedes else None) if args.launch else continue_campaign(args.resume.resolve())
