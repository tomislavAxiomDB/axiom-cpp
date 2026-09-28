#!/usr/bin/env python3
"""Finish only the unstarted Splinter arm; preserve the failed frozen campaign."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import growth_campaign as growth
import growth_inputs as settings

HERE = pathlib.Path(__file__).resolve().parent
c = settings.c
FAILED = pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k')
BUILD = pathlib.Path('/home/ubuntu/axiom-growth-build.x0nnr9_k')
EXPECTED_STREAM = 8670319918756205816


def prior_arms():
    child = growth.child_path(FAILED)
    return [(arm, child / 'runs' / (arm + '-growth-x0nnr9-k'))
            for arm in ('axiom-on', 'rocks')]


def verify_failed_setup():
    assert json.loads((FAILED / 'status.json').read_text())['state'] == 'HALTED'
    launch = json.loads((FAILED / 'launch.json').read_text())
    failed_run = growth.child_path(FAILED) / 'runs/splinter-growth-x0nnr9-k'
    candidate = json.loads((failed_run / 'candidate.json').read_text())
    for unit in (launch['unit'], candidate['unit']):
        assert c.base.command('systemctl', '--user', 'show', unit, '-p', 'MainPID', '--value').strip() == '0'
        assert c.base.command('systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value').strip() == 'inactive'
    assert (failed_run / 'service.log').read_text().rstrip().endswith('Splinter arm refused: discard-scope')
    for name in ('tracked-service.status', 'preparation.env', 'permission-change.env', 'run.log', 'discard.log'):
        assert not (failed_run / name).exists(), 'refuse continuation after engine/preparation start'
    c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=FAILED)
    c.base.command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=failed_run)
    for _, path in prior_arms():
        c.base.completed(path)
        c.base.command('sha256sum', '--check', '--quiet', 'offered-analysis.sha256', cwd=path)
        data = json.loads((path / 'summary.json').read_text())
        assert data['validation'] == 'PASS'
        assert data['complete']['offered_stream_hash'] == EXPECTED_STREAM
        assert all(p['generator_qualified'] for p in data['phases'])
    c.build_phases.no_measurement()


def existing_report(arm, path):
    data = json.loads((path / 'summary.json').read_text())
    keys = ('load_inserts_s', 'phases', 'complete', 'whole_process_resources',
            'config', 'load', 'load_value_sizes')
    return dict(profile='mixgraph-growth-variable', root=str(path), arm=arm,
                **{key: data[key] for key in keys})


def continuation(root):
    assert not (root / 'status.json').exists(), 'no automatic retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        verify_failed_setup()
        child = growth.child_path(root)
        settings.configure(child)
        previous = prior_arms()[-1][1]
        result, identity = c.base.launch_arm(child, BUILD, 'splinter', previous,
            support_root=root / 'helpers', splinter_disk_bytes=settings.SPLINTER_DISK_BYTES)
        c.base.publish(root, 'RUNNING', arm='splinter', active=identity, continues=str(FAILED))
        c.base.wait_inactive(result, identity['unit'])
        c.base.publish(root, 'REPORTING', arm='splinter', result=str(result))
        report = c.report_offered.report(result, 'splinter')
        assert report['config']['workload_model'] == 'mixgraph-growth-variable'
        assert report['complete']['offered_stream_hash'] == EXPECTED_STREAM
        assert all(p['generator_qualified'] for p in report['phases'])
        c.base.freeze(result, 'offered-analysis.sha256',
            [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
        reports = [existing_report(arm, path) for arm, path in prior_arms()]
        reports.append(dict(profile='mixgraph-growth-variable', **report))
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'GROWTH_VARIABLE_KV_COMPLETE', comparison=str(root / 'comparison.json'),
            continues=str(FAILED), remaining='analysis; repetitions; new-key point locality; recovery/durability')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'growth-splinter-continuation.json'
    assert not marker.exists(), 'continuation already submitted'
    verify_failed_setup()
    assert shutil.disk_usage('/home/ubuntu').free >= 1174 * 2**20, 'one-arm evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-growth-splinter.20260927.', dir='/home/ubuntu'))
    # Copy the exact original support; replace only the capacity-aware launcher.
    for name in dict.fromkeys((*c.SUPPORT, *c.OWN, *growth.OWN)):
        shutil.copy2(FAILED / name, root / name)
    shutil.copy2(pathlib.Path(c.base.__file__), root / 'transition_campaign.py')
    shutil.copy2(__file__, root / pathlib.Path(__file__).name)
    shutil.copy2(HERE / 'test_growth_tools.py', root / 'test_growth_tools.py')
    shutil.copytree(FAILED / 'helpers', root / 'helpers')
    child = growth.child_path(root)
    (child / 'runs').mkdir(parents=True)
    for name in (*c.SUPPORT, *c.OWN):
        os.link(root / name, child / name)
    os.link(root / 'offered_progress.py', child / 'phase_progress.py')
    os.link(root / 'GROWTH-VARIABLE-KV.md', child / 'TRANSITIONS.md')
    c.save(child / 'profile.json', dict(profile='mixgraph-growth-variable', schedule=settings.SCHEDULE,
        rates=settings.RATES, records=5000000000, seed=c.SEED, workers=96, load_workers=16,
        splinter_disk_bytes=settings.SPLINTER_DISK_BYTES, parent=str(root), continues=str(FAILED)))
    c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-growth-splinter-' + tag + '.service'
    config = dict(root=str(root), unit=unit, build=str(BUILD), continues=str(FAILED),
        retained_results={arm: str(path) for arm, path in prior_arms()}, order=['splinter'],
        change='match launch discard_bytes to previously authorized 2048GiB runner/engine/validator',
        no_engine_changes=True, no_stop_request=True, parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        subprocess.run([sys.executable, '-B', root / 'test_growth_tools.py'],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / pathlib.Path(__file__).name, '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--launch', action='store_true')
    mode.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continuation(args.resume.resolve())
