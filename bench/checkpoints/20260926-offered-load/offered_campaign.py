#!/usr/bin/env python3
"""Detached serial5B C/mixed offered-load curves with qualified native bindings."""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
TOOLS = HERE.parent / '20260925-f-and-transitions'
if TOOLS.exists():
    sys.path.insert(0, str(TOOLS))
import build_phases
import transition_campaign as base
import transition_inputs as inputs
import reclaim_transition_scratch as reclaim
import report_offered

BUILD = pathlib.Path('/home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build')
QUALIFICATION = BUILD.parent / 'native-qualification'
PREVIOUS = pathlib.Path('/home/ubuntu/axiom-idle-tail.20260926.iowxiq_w/runs/axiom-on-iowxiq-w')
OLD_ROCKS = pathlib.Path('/home/ubuntu/axiom-moving-locality.20260925.0kljrx8r/runs/rocks-0kljrx8r')
ZIPFIAN_GATE = pathlib.Path('/home/ubuntu/axiom-offered-zipfian.20260926.SqHyLnQ2')
ORDER = ['axiom-on', 'rocks', 'splinter']
GRIDS = {'C': [100000, 200000, 350000, 500000, 650000, 800000],
         'M1': [100000, 200000, 300000, 400000, 500000, 650000]}
SEED = 2026092601
ORIGINAL_AXIOM = inputs.axiom_runner
ORIGINAL_ROCKS = inputs.rocks_runner
ORIGINAL_SPLINTER = inputs.splinter_runner
SUPPORT = ('transition_campaign.py', 'transition_inputs.py', 'check_phase_predecessor.py',
           'validate_phases.py', 'report_phases.py', 'build_phases.py', 'reclaim_transition_scratch.py')
OWN = ('offered_campaign.py', 'validate_offered.py', 'report_offered.py', 'offered_progress.py',
       'test_offered_tools.py', 'DECISION.md')


def save(path, data):
    with path.open('x') as out:
        out.write(json.dumps(data, indent=2) + '\n')


def profile_root(root, profile):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / (profile.lower() + '.' + profile.lower() + '-' + tag)


def configure(root, profile):
    inputs.SCHEDULE = ','.join(profile + ':180000' for _ in GRIDS[profile])
    inputs.SEED = SEED
    inputs.INSERT_BUDGET = 0
    base.ORDER = ORDER
    rates = ','.join(map(str, GRIDS[profile]))
    def adjust(text):
        text = inputs.replace_once(text, '-p phase.sample_ms=1000',
            '-p phase.sample_ms=1000 -p offered.rates=' + rates +
            ' -p offered.arrivals=poisson -p offered.key_domain=initial -p offered.queue_capacity=65536')
        validator = shlex.quote(str(root / 'validate_offered.py'))
        if 'python3 "$result/validate_phases.py"' in text:
            text = inputs.replace_once(text, 'python3 "$result/validate_phases.py"', 'python3 ' + validator)
        else:
            text = inputs.replace_once(text, 'python3 validate_phases.py', 'python3 ' + validator)
        text = inputs.replace_once(text, '--schedule ' + inputs.SCHEDULE,
                                   '--schedule ' + inputs.SCHEDULE + ' --rates ' + rates)
        return text.replace('PHASE_RUN_STARTED', 'OFFERED_RUN_STARTED').replace('PHASE_COMPLETE', 'OFFERED_COMPLETE')
    def splinter():
        text = inputs.replace_once(ORIGINAL_SPLINTER(), 'restore() {\n    identity; idle\n',
            'restore() {\n    identity; idle\n'
            '    if [[ $(field "$status" permission_restore) == PASS && '
            '$(stat -c "%U:%G %a" "$raw") == "root:disk 660" ]]; then return; fi\n')
        return adjust(text)
    inputs.axiom_runner = lambda: adjust(ORIGINAL_AXIOM())
    inputs.rocks_runner = lambda r: adjust(ORIGINAL_ROCKS(r))
    inputs.splinter_runner = splinter


def verify_gate():
    base.command('sha256sum', '--check', '--quiet', 'offered-build.sha256', cwd=BUILD)
    base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=QUALIFICATION)
    assert json.loads((QUALIFICATION / 'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    events = [json.loads(s) for s in (ZIPFIAN_GATE / 'calibration.jsonl').read_text().splitlines()]
    final = next(e for e in events if e['event'] == 'offered_final')['slots'][0]['ops']['READ']
    assert next(e for e in events if e['event'] == 'offered_complete')['valid']
    assert final['rejected'] == 0 and final['producer_lag']['p99_us'] <= 100


def continue_campaign(root):
    assert not (root / 'status.json').exists(), 'automatic restart forbidden'
    previous = PREVIOUS
    last_rocks = OLD_ROCKS
    reports = []
    try:
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        verify_gate()
        for profile in GRIDS:
            child = profile_root(root, profile)
            configure(child, profile)
            streams = []
            for arm in ORDER:
                base.completed(previous)
                if arm == 'rocks':
                    # Retire only exact inactive Rocks DB files; the reusable
                    # guard verifies owner, device, metadata archive and open FDs.
                    reclaim.OLD = last_rocks
                    reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                    reclaim.main(child / 'retired-rocks-scratch.json')
                    assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch space'
                result, identity = base.launch_arm(child, root / 'bundle', arm, previous)
                base.publish(root, 'RUNNING', profile=profile, arm=arm, active=identity)
                base.wait_inactive(result, identity['unit'])
                base.publish(root, 'REPORTING', profile=profile, arm=arm, result=str(result))
                report = report_offered.report(result, arm)
                reports.append(dict(profile=profile, **report))
                streams.append(report['complete']['offered_stream_hash'])
                base.freeze(result, 'offered-analysis.sha256', [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                previous = result
                if arm == 'rocks':
                    last_rocks = result
            assert len(set(streams)) == 1, 'different request streams across measured engines'
        save(root / 'comparison.json', reports)
        base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        base.publish(root, 'OFFERED_INITIAL_COMPLETE', comparison=str(root / 'comparison.json'),
                     remaining='analyze curves, concurrency scaling, repetitions and remaining parent evaluation stages')
    except BaseException as error:
        base.publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch(replace_unlaunched=None):
    receipt = HERE / ('launch-after-unlaunched.json' if replace_unlaunched else 'launch.json')
    assert not receipt.exists(), 'already launched'
    if replace_unlaunched:
        prior = json.loads((HERE / 'launch.json').read_text())
        assert pathlib.Path(prior['root']) == replace_unlaunched.resolve()
        assert json.loads((replace_unlaunched / 'status.json').read_text())['state'] == 'HALTED'
        assert not list(replace_unlaunched.rglob('candidate.json'))
        assert not list(replace_unlaunched.rglob('tracked-service.status'))
        assert base.command('systemctl', '--user', 'show', prior['unit'], '-p', 'MainPID', '--value').strip() == '0'
    base.completed(PREVIOUS)
    build_phases.no_measurement()
    verify_gate()
    assert shutil.disk_usage('/home/ubuntu').free >= 1474 * 2**20, 'root evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-offered-curves.20260926.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    for name in SUPPORT:
        shutil.copy2(TOOLS / name, root / name)
    for name in OWN:
        shutil.copy2(HERE / name, root / name)
    bundle = root / 'bundle'
    (bundle / 'bin').mkdir(parents=True)
    result = json.loads((BUILD / 'build-result.json').read_text())
    for name in result['binaries']:
        os.link(BUILD / 'bin' / name, bundle / 'bin' / name)
    shutil.copy2(BUILD / 'build-result.json', bundle / 'build-result.json')
    shutil.copy2(QUALIFICATION / 'qualification-result.json', bundle / 'qualification-result.json')
    base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
    for profile in GRIDS:
        child = profile_root(root, profile)
        (child / 'runs').mkdir(parents=True)
        for name in (*SUPPORT, *OWN):
            os.link(root / name, child / name)
        os.link(root / 'offered_progress.py', child / 'phase_progress.py')
        os.link(root / 'DECISION.md', child / 'TRANSITIONS.md')
        save(child / 'profile.json', dict(profile=profile, rates=GRIDS[profile], seed=SEED,
                                        parent=str(root), records=5000000000, workers=96))
        base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))
    unit = 'axiom-ycsb-offered-queue-' + tag + '.service'
    config = dict(root=str(root), unit=unit, build=str(BUILD), qualification=str(QUALIFICATION),
                  grids=GRIDS, order=ORDER, predecessor=str(PREVIOUS), seed=SEED, no_stop_request=True,
                  authorization='user comprehensive evaluation2026-09-23, Stage3 offered load/latency',
                  parent_evaluation_complete=False)
    save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        subprocess.run([sys.executable, '-B', root / 'test_offered_tools.py'],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()) +
                [ZIPFIAN_GATE / 'calibration.jsonl'])
    save(receipt, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
                    '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
                    sys.executable, '-B', str(root / 'offered_campaign.py'), '--continue', str(root)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    g = parser.add_mutually_exclusive_group(required=True)
    g.add_argument('--launch', action='store_true')
    g.add_argument('--continue', dest='resume', type=pathlib.Path)
    parser.add_argument('--replace-unlaunched', type=pathlib.Path)
    a = parser.parse_args()
    if a.launch:
        launch(a.replace_unlaunched)
    else:
        continue_campaign(a.resume.resolve())
