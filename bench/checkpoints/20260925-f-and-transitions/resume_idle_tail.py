#!/usr/bin/env python3
"""Explicitly continue the completed native qualification after its parser bug."""
import argparse
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import idle_tail_campaign as candidate
import qualify_idle_tail as qualify
import report_phases
import validate_phases

base = candidate.base
HERE = pathlib.Path(__file__).resolve().parent
OLD = pathlib.Path('/home/ubuntu/axiom-idle-tail.20260925.nj8x__44')


def resume(root):
    assert not (root / 'status.json').exists(), 'no automatic restart'
    try:
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        candidate.configure()
        result, identity = base.launch_arm(root, root / 'bundle', 'axiom-on', candidate.PREVIOUS)
        base.publish(root, 'RUNNING', active=identity, idle_tail_policy=candidate.POLICY,
                     continued_from=str(OLD), parser_only_fix=True)
        base.wait_inactive(result, identity['unit'])
        base.publish(root, 'REPORTING', result=str(result))
        log = (result / 'run.log').read_text()
        assert 'idle_tail_policy=retain-bounded' in log
        activation = '[pipeline-cache] idle-write-tail retained reservation_bytes=' in log
        report = report_phases.report(result, 'axiom-retain-bounded')
        subprocess.run([sys.executable, '-B', root / 'report_locality.py', result], check=True)
        reports = []
        for name in ('axiom-on', 'axiom-off'):
            previous = candidate.CURRENT / 'runs' / (name + '-0kljrx8r')
            base.command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=previous)
            reports.append(json.loads((previous / 'transition-analysis.json').read_text()))
        candidate.locality.compare(root, reports + [report])
        candidate.save(root / 'candidate-result.json', dict(state='MEASURED', result=str(result),
            retained_tail_exercised=activation, policy=candidate.POLICY,
            acceptance='Review throughput, latency, budget, load and cleanup against existing controls',
            record_cache_implemented=False, live_reservation_shrink_implemented=False))
        base.publish(root, 'CANDIDATE_MEASURED', retained_tail_exercised=activation,
                     improvement_not_automatically_claimed=True, results=str(root / 'RESULTS.md'))
    except BaseException as error:
        base.publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch(after_headroom=False):
    ledger = HERE / ('idle-tail-continuation2.json' if after_headroom else 'idle-tail-continuation.json')
    assert not ledger.exists(), 'already continued'
    if after_headroom:
        prior = json.loads((HERE / 'idle-tail-continuation.json').read_text())
        prior_root = pathlib.Path(prior['root'])
        assert json.loads((prior_root / 'status.json').read_text())['error'] == 'next-arm evidence headroom'
        assert not list((prior_root / 'runs').iterdir()), 'a benchmark already launched'
        assert base.command('systemctl', '--user', 'show', prior['unit'], '-p', 'MainPID', '--value').strip() == '0'
    assert shutil.disk_usage('/home/ubuntu').free >= (1024 + 160) * 2**20, 'launch evidence headroom'
    assert json.loads((OLD / 'status.json').read_text())['error'] == "'threadcount'"
    old_unit = json.loads((OLD / 'launch.json').read_text())['unit']
    assert base.command('systemctl', '--user', 'show', old_unit, '-p', 'MainPID', '--value').strip() == '0'
    assert candidate.ready()
    base.completed(candidate.PREVIOUS)
    qualify.build_phases.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=OLD)
        assert qualify.source_hashes() == json.loads((OLD / 'source-hashes.json').read_text())
        for name, count in (('focused', 12), ('regression', 61)):
            assert f'100% tests passed, 0 tests failed out of {count}' in (OLD / (name + '.log')).read_text()
        content = (OLD / 'native-content.log').read_text()
        assert 'PASS native values, overwrites, scans, EOF, preparation and clean reopen' in content
        dest = OLD / 'bundle/qualification/phases'
        props = qualify.properties(dest / 'properties.txt')
        metrics = validate_phases.check_metrics(dest / 'phases.jsonl', 10000000,
                                                 qualify.TINY, qualify.run_clients(props))
        log = (OLD / 'native-phases.log').read_text()
        metrics['native'] = validate_phases.check_native(log, 'axiom', False, True, metrics)
        assert 'idle_tail_policy=retain-bounded' in log
        assert '[pipeline-cache] idle-write-tail retained reservation_bytes=' in log
        assert metrics['config']['seed'] == candidate.locality.SEED
        build = pathlib.Path(json.loads((OLD / 'build-identity.json').read_text())['build'])
        digest = qualify.build_phases.digest
        assert digest(OLD / 'bundle/bin/axiom') == digest(build / 'ycsb')
        assert digest(OLD / 'bundle/libaxiom_core.a') == digest(build / 'axiom-build/libaxiom_core.a')
        root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-idle-tail.20260926.', dir='/home/ubuntu'))
        (root / 'runs').mkdir()
        for path in OLD.glob('*.py'):
            shutil.copy2(path, root / path.name)
        for name in ('resume_idle_tail.py', 'qualify_idle_tail.py', 'test_idle_tail_campaign.py'):
            shutil.copy2(HERE / name, root / name)
        for name in ('LOCALITY.md', 'TRANSITIONS.md', 'source-hashes.json'):
            shutil.copy2(OLD / name, root / name)
        bundle = root / 'bundle'
        shutil.copytree(OLD / 'bundle', bundle, copy_function=os.link)
        candidate.save(bundle / 'qualification-result.json', dict(state='QUALIFIED',
            evidence_root=str(OLD), focused_tests=12, regression_tests=61,
            content='PASS', phases='PASS', run_clients=qualify.run_clients(props),
            policy=candidate.POLICY, parser_only_fix=True,
            record_cache_implemented=False, live_reservation_shrink_implemented=False))
        candidate.save(bundle / 'qualification-summary.json', metrics)
        candidate.save(bundle / 'build-result.json', dict(state='QUALIFIED',
            binaries={'axiom': digest(bundle / 'bin/axiom')},
            native_core_sha256=digest(bundle / 'libaxiom_core.a')))
        base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
        evidence = [OLD / name for name in ('status.json', 'commands.json', 'source-hashes.json',
                    'focused.log', 'regression.log', 'native-content.log', 'native-phases.log')]
        base.freeze(root, 'prior-evidence.sha256', evidence)
        tag = root.name.rsplit('.', 1)[1].replace('_', '-')
        unit = 'axiom-ycsb-eval-static-idle-tail-resume-' + tag + '.service'
        config = dict(root=str(root), unit=unit, continued_from=str(OLD),
            reason='validation parser used threadcount instead of runthreadcount',
            binary_sha256=digest(bundle / 'bin/axiom'), no_stop_request=True,
            records=5000000000, policy=candidate.POLICY, no_new_control=True)
        candidate.save(root / 'launch.json', config)
        with (root / 'runner-gates.log').open('x') as out:
            subprocess.run([sys.executable, '-B', root / 'test_idle_tail_campaign.py'],
                           stdout=out, stderr=subprocess.STDOUT, check=True)
        base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
        candidate.save(ledger, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', str(root / 'resume_idle_tail.py'), '--continue', str(root)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--launch', action='store_true')
    mode.add_argument('--launch-after-headroom', action='store_true')
    mode.add_argument('--continue', dest='root', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch or args.launch_after_headroom:
        launch(args.launch_after_headroom)
    else:
        resume(args.root.resolve())
