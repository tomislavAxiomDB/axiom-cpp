#!/usr/bin/env python3
"""Duration-only two-hour MixGraph, reusing qualified immutable binaries."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import mixgraph_inputs as settings

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
PRIOR = pathlib.Path('/home/ubuntu/axiom-mixgraph.20260926.otas8dp2')
PRIOR_RUNS = PRIOR / 'mixgraph.mixgraph-otas8dp2/runs'
PREDECESSOR = PRIOR_RUNS / 'splinter-mixgraph-otas8dp2'
OLD_ROCKS = PRIOR_RUNS / 'rocks-mixgraph-otas8dp2'
BUILD = pathlib.Path('/home/ubuntu/axiom-mixgraph-build.otas8dp2')
SCHEDULE = ','.join(['M1:1200000'] * 6)
OWN = ('aging_mixgraph.py', 'test_aging_mixgraph.py', 'AGING-MIXGRAPH.md')


def configure(root):
    settings.configure(root)
    # Runner generation reads this shared schedule lazily. All command and
    # validator occurrences therefore use the identical extended duration.
    c.inputs.SCHEDULE = SCHEDULE


def inherited_gates():
    assert json.loads((PRIOR / 'status.json').read_text())['state'] == 'MIXGRAPH_INITIAL_COMPLETE'
    c.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=PRIOR)
    reports = json.loads((PRIOR / 'comparison.json').read_text())
    assert [r['arm'] for r in reports] == c.ORDER
    assert len({r['complete']['offered_stream_hash'] for r in reports}) == 1
    for report in reports:
        assert report['complete']['valid'] and all(p['generator_qualified'] for p in report['phases'])
        c.base.completed(pathlib.Path(report['root']))
    assert json.loads((BUILD / 'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=BUILD)


def freeze_packet(root):
    (root / 'runs').mkdir()
    # Copy already qualified support, never edit historical hardlinked packets.
    for name in (*c.SUPPORT, *c.OWN, 'mixgraph_inputs.py'):
        shutil.copy2(PRIOR / name, root / name)
    for name in OWN:
        shutil.copy2(HERE / name, root / name)
    shutil.copytree(PRIOR / 'helpers', root / 'helpers')
    os.link(root / 'offered_progress.py', root / 'phase_progress.py')
    os.link(root / 'AGING-MIXGRAPH.md', root / 'TRANSITIONS.md')
    shutil.copy2(PRIOR / 'MIXGRAPH.md', root / 'inherited-model-decision.md')


def continuation(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        c.base.publish(root, 'CHECKING_INHERITED_QUALIFICATION', build=str(BUILD))
        c.build_phases.no_measurement()
        inherited_gates()
        assert shutil.disk_usage(root).free >= 2300 * 2**20, 'two-hour durable evidence headroom'
        configure(root)
        previous = PREDECESSOR
        reports, hashes = [], []
        for arm in c.ORDER:
            c.base.completed(previous)
            if arm == 'rocks':
                c.reclaim.OLD = OLD_ROCKS
                c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + OLD_ROCKS.name + '/db')
                c.reclaim.main(root / 'retired-rocks-scratch.json')
                assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
            result, identity = c.base.launch_arm(root, BUILD, arm, previous, support_root=root / 'helpers')
            c.base.publish(root, 'RUNNING', profile='mixgraph-prefix-2h', arm=arm, active=identity)
            c.base.wait_inactive(result, identity['unit'])
            c.base.publish(root, 'REPORTING', arm=arm, result=str(result))
            report = c.report_offered.report(result, arm)
            assert report['config']['workload_model'] == 'mixgraph-prefix'
            assert report['complete']['scheduled_us'] == 7200000000
            assert all(p['generator_qualified'] for p in report['phases'])
            hashes.append(report['complete']['offered_stream_hash'])
            assert len(set(hashes)) == 1, 'offered streams differ'
            c.base.freeze(result, 'offered-analysis.sha256',
                          [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
            reports.append(dict(profile='mixgraph-prefix-2h', **report))
            previous = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'MIXGRAPH_2H_COMPLETE', comparison=str(root / 'comparison.json'),
            remaining='extended new-insert/variable-KV realism; post-aging reopen; broader evaluation')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'aging-mixgraph-launch.json'
    assert not marker.exists(), 'already submitted'
    c.build_phases.no_measurement()
    inherited_gates()
    assert shutil.disk_usage('/home/ubuntu').free >= 2300 * 2**20, 'two-hour evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-mixgraph-aging.20260927.', dir='/home/ubuntu'))
    freeze_packet(root)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-mixgraph-aging-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor=str(PREDECESSOR), build=str(BUILD),
        schedule=SCHEDULE, rates=settings.RATES, order=c.ORDER, records=5000000000,
        workers=96, load_workers=16, seed=c.SEED, workload_seconds_per_engine=7200,
        authorization='User2026-09-27: two hours per engine; use MixGraph',
        no_stop_request=True, parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        subprocess.run([sys.executable, '-B', root / 'test_aging_mixgraph.py'],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'aging_mixgraph.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continuation(args.resume.resolve())
