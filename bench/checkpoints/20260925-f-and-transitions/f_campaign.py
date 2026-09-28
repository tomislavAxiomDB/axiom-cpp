#!/usr/bin/env python3
"""Current-engine F OFF -> ON; detached, serial, validated, never auto-stopped."""
import argparse
import importlib.util
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-rolling-oversized')
HERE = REPO / 'bench/checkpoints/20260925-f-and-transitions'
PRIOR = HERE.parent / '20260924-relative-sizing'
sys.path.insert(0, str(PRIOR))
import prepare
import finish
import followup
from shared_followup import publish

SPEC = importlib.util.spec_from_file_location('close_check',
    HERE.parent / '20260925-close-admission/run_5b.py')
close_check = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(close_check)
INITIAL = pathlib.Path('/home/ubuntu/axiom-close-m1-off.20260925.0ci6i5wg')
SHA = '40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f'
ORDER = ['F-off', 'F-on']
require, command, digest = prepare.require, prepare.command, prepare.digest
support, campaign, reports = prepare.support, prepare.campaign, finish.reports
FILES = ('ycsb', 'validate.py', 'verify_cache_mode.py', 'verify_full_cache.py',
    'verify_fold_policy.py', 'verify_workspace.py', 'sample_process_system_io.sh',
    'stop_tracked_ycsb_run.sh', 'progress.py', 'source-commit.txt', 'source.patch',
    'source.tar.gz', 'source-additions.tar.gz', 'build-config.txt',
    'qualified-gates.log', 'qualified-sources.json', 'qualified-result.json')


def arm(name):
    require(name in ORDER, 'unrequested arm')
    return dict(workload='F', records=5_000_000_000, operations=1_000_000_000,
                sharing=name == 'F-on')


def runner_text():
    # Existing F implementation/proportions/validators stay byte-identical.
    # Only the outer profile allowlist changes from E/M1 to the requested F.
    return campaign.replace_one((INITIAL / 'runner.sh').read_text(),
        '[[ $workload == M1 || $workload == E ]] || fail unrequested-workload',
        '[[ $workload == F ]] || fail unrequested-workload')


def completed(root):
    config = json.loads((root / 'candidate.json').read_text())
    if root == INITIAL:
        close_check.identity(root)
        require(config['unit'] == 'axiom-ycsb-eval-static-close-5b-off-0ci6i5wg.service',
                'wrong initial service')
        settings = dict(workload='M1', records=5_000_000_000,
                        operations=1_000_000_000, sharing=False)
    else:
        name = config.get('arm')
        settings = arm(name)
        require(config.get('candidate') == 'f-sharing-close' and
            config.get('root') == str(root) and config.get('binary_sha256') == SHA and
            config.get('qualification_only') is False and
            type(config.get('sharing')) is bool and
            all(config.get(k) == v for k, v in settings.items()), 'wrong F identity')
        require(config['unit'].startswith('axiom-ycsb-eval-static-f-pair-') and
            config['unit'].endswith('-' + name.lower() + '.service'), 'wrong F service')
        require((root / 'runner.sh').read_text() == runner_text(), 'runner changed')
    campaign.SHA = SHA
    status, summary = campaign.verify_completed(root, config['unit'], settings)
    if root == INITIAL:
        require(status['service_pid'] == '3376346' and
            status['service_start_ticks'] == '71647089' and status['ycsb_pid'] == '3376636' and
            status['ycsb_start_ticks'] == '71654082', 'wrong initial process identity')
        command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root)
    return status, summary


def check_f_calls(calls, operations):
    require(calls.get('READ') == operations and set(calls) <= {'READ', 'UPDATE'} and
        0 < calls.get('UPDATE', 0) < operations, 'wrong F engine-call accounting')


def check_cache_mode(shared, sharing):
    require(shared.get('validation') == 'PASS', 'cache validation failed')
    if sharing:
        # The qualified ON verifier predates the OFF wrapper and reports
        # sharing_exercised, not sharing_enabled. Preserve its original output.
        require(shared.get('sharing_exercised') is True and
                shared.get('sharing_enabled', True) is True and
                shared.get('charged_peak_loan_bytes', 0) > 0, 'sharing not exercised')
    else:
        require(shared.get('sharing_enabled') is False and
                shared.get('charged_peak_loan_bytes') == 0, 'off cache borrowed')


def report(root, settings):
    completed(root)
    observation = close_check.close_observation((root / 'run.log').read_text())
    require(observation['optional_admissions_after_close'] == 0, 'late optional admission')
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=settings['sharing'])
    reports.check_report_inputs(settings, analysis)
    check_f_calls(analysis['workload_calls'], settings['operations'])
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root / 'shared-cache.json').read_text())
    check_cache_mode(shared, settings['sharing'])
    text = reports.report_text('Close-fixed F sharing ' + ('ON' if settings['sharing'] else 'OFF'),
                              settings, analysis, sharing, shared, topology, widths)
    text += ('\nEngineering-mechanism ablation. Both arms use the exact current close-fixed '
             'engine/runner and settings except sharing. Independent random streams/topologies; '
             'one trial per arm, not a statistical or paired-seed claim.\n\n```json\n' +
             json.dumps(observation, indent=2) + '\n```\n')
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing),
        ('close-admission.json', observation)):
        reports.save_json(root / name, value)
        artifacts.append(root / name)
    reports.immutable(root / 'RESULTS.md', text.encode())
    artifacts.append(root / 'RESULTS.md')
    snapshot = root / 'analysis-tools'
    snapshot.mkdir()
    for source in (pathlib.Path(__file__).resolve(), pathlib.Path(close_check.__file__),
        pathlib.Path(finish.__file__), pathlib.Path(finish.geometry.__file__),
        pathlib.Path(finish.effective_k.__file__), pathlib.Path(reports.__file__),
        pathlib.Path(campaign.__file__), pathlib.Path(support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__),
        pathlib.Path(reports.analyze_cache_sharing.__file__), REPO / 'bench/analyze_ycsb_interval.py'):
        target = snapshot / source.name
        reports.immutable(target, source.read_bytes())
        artifacts.append(target)
    support.freeze(root, 'analysis-results.sha256', artifacts)
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=root)
    return analysis


def launch_arm(root, name, previous):
    require(shutil.disk_usage(root).free >= (768 + 150) * 2**20, 'next-arm evidence headroom')
    old, _ = completed(previous)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=previous)
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    config = json.loads((root / 'launch.json').read_text())
    require(config['root'] == str(root) and config['order'] == ORDER and
            config['binary_sha256'] == SHA, 'wrong campaign')
    result = root / 'runs' / name
    result.mkdir()
    for filename in FILES + ('runner.sh', 'decision-record.md', 'f_campaign.py'):
        os.link(root / filename, result / filename)
    unit = 'axiom-ycsb-eval-static-f-pair-' + config['tag'] + '-' + name.lower() + '.service'
    settings = arm(name)
    env = dict(unit=unit, workload='F', records=str(settings['records']),
        sharing=str(settings['sharing']).lower(), expected_binary_sha256=SHA,
        implementation_version='V39-v10-close-F-sharing', predecessor=str(previous),
        prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    paths = [previous / n for n in ('tracked-service.status', 'input.sha256', 'manifest.sha256',
                                    'completed-results.sha256', 'analysis-results.sha256')]
    paths += [previous / line.split(None, 1)[1] for line in
              (previous / 'completed-results.sha256').read_text().splitlines()]
    support.freeze(result, 'predecessor.sha256', paths)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    candidate = dict(root=str(result), unit=unit, candidate='f-sharing-close',
        binary_sha256=SHA, arm=name, predecessor=str(previous), qualification_only=False,
        campaign=str(root), argv=argv, no_stop_request=True, **settings)
    (result / 'candidate.json').write_text(json.dumps(candidate, indent=2) + '\n')
    support.freeze(result, 'input.sha256', [p for p in result.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    command('bash', '-n', str(result / 'runner.sh'))
    subprocess.run(argv, check=True)
    return result, candidate


def pair_report(root, results):
    off, on = results
    rows = [(label, off[key], on[key]) for label, key in (
        ('Workload including cleanup tx/s', 'throughput_including_cleanup_ops_s'),
        ('Whole-process RSS HWM GiB', 'peak_process_RSS_GiB'),
        ('Workload CPU us/tx', 'workload_cpu_us_per_operation'))]
    rows = [(label, off['metrics'][key], on['metrics'][key]) for label, key in (
        ('Load inserts/s', 'Load throughput(ops/sec)'), ('F logical tx/s', 'Run throughput(ops/sec)'),
        ('Cleanup seconds', 'Run cleanup(sec)'))] + rows
    text = ('# F sharing comparison — current close-fixed engine\n\n'
        'Fresh5B +1B F per arm,16/96clients,608MiB pipeline,64KiB floor,WALoff,targetFPR2.5%. '
        'Only sharing changes; independent random streams/topologies, one trial each. '
        'This is an engineering-mechanism ablation, not a core TRLMap ablation.\n\n'
        '| Metric | OFF | ON |\n|---|---:|---:|\n')
    text += '\n'.join(f'| {label} | {a:,.6f} | {b:,.6f} |' for label, a, b in rows) + '\n'
    text += '\nPer-arm complete metrics, qualifications and caveats: [OFF](runs/F-off/RESULTS.md), [ON](runs/F-on/RESULTS.md).\n'
    text += '\nF complete does not finish the user request: continuous-phase target3 is next, then the larger evaluation remains open.\n'
    reports.immutable(root / 'RESULTS.md', text.encode())
    support.freeze(root, 'summary-results.sha256', [root / 'RESULTS.md'])


def continuation(root):
    require(not (root / 'status.json').exists(), 'no automatic restart')
    previous = INITIAL
    try:
        results = []
        for name in ORDER:
            result, config = launch_arm(root, name, previous)
            publish(root, 'FULL_RUNNING', arm=name, successor=config)
            followup.wait_inactive(config['unit'], result / 'tracked-service.status')
            publish(root, 'REPORTING', arm=name, result=str(result))
            results.append(report(result, arm(name)))
            previous = result
        pair_report(root, results)
        publish(root, 'F_COMPLETE', results=str(root / 'RESULTS.md'),
            next_requested='continuous phases on one open DB; driver implementation/qualification next',
            requested_sequence_complete=False)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    require(not (HERE / 'launch.json').exists(), 'campaign already launched')
    require(shutil.disk_usage('/home/ubuntu').free >= (768 + 320) * 2**20,
            'two-arm evidence headroom')
    completed(INITIAL)
    require(support.live('axiom-ycsb-eval-static-close-report-0ci6i5wg.service') ==
            dict(MainPID='0', ActiveState='inactive'), 'close reporter active')
    require(json.loads((INITIAL / 'qualified-result.json').read_text())['gates'] == 53 and
            digest(INITIAL / 'ycsb') == SHA, 'wrong qualified engine')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-f-sharing.20260925.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-f-pair-' + tag + '.service'
    (root / 'runs').mkdir()
    for name in FILES:
        os.link(INITIAL / name, root / name)
    (root / 'runner.sh').write_text(runner_text())
    shutil.copy2(HERE / 'README.md', root / 'decision-record.md')
    shutil.copy2(HERE / 'f_campaign.py', root / 'f_campaign.py')
    shutil.copy2(HERE / 'test_f_campaign.py', root / 'test_f_campaign.py')
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(root / 'f_campaign.py'), '--continue', str(root)]
    config = dict(root=str(root), tag=tag, unit=unit, order=ORDER, binary_sha256=SHA,
        predecessor=str(INITIAL), argv=argv, no_stop_request=True,
        authorization='User2026-09-25: finish F sharing comparison, then target3 continuous phases.')
    (root / 'launch.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    command('bash', '-n', str(root / 'runner.sh'))
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    reports.immutable(HERE / 'launch.json', (json.dumps(config, indent=2) + '\n').encode())
    subprocess.run(argv, check=True)
    print(json.dumps(config, indent=2), flush=True)


def finish_report_only(root):
    state = json.loads((root / 'status.json').read_text())
    require(state['state'] == 'HALTED' and state['error'] == "'sharing_enabled'", 'unexpected report failure')
    require(command('systemctl', '--user', 'show', 'axiom-ycsb-eval-static-f-pair-a0yqq3lt.service',
                    '-p', 'MainPID', '--value').strip() == '0', 'coordinator still running')
    for name in ORDER:
        completed(root / 'runs' / name)
    reports.immutable(root / 'reporting-failure.json', (root / 'status.json').read_bytes())
    reports.immutable(root / 'report-repair.py', pathlib.Path(__file__).read_bytes())
    off = json.loads((root / 'runs/F-off/standalone-analysis.json').read_text())
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root / 'runs/F-off')
    on = report(root / 'runs/F-on', arm('F-on'))
    pair_report(root, [off, on])
    publish(root, 'F_COMPLETE', results=str(root / 'RESULTS.md'),
            report_repair='ON cache verifier schema; native measurements unchanged',
            next_requested='continuous phases; build and qualify common driver next',
            requested_sequence_complete=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--continue', dest='continuation', type=pathlib.Path)
    choice.add_argument('--finish-report-only', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch:
        start()
    elif args.finish_report_only:
        finish_report_only(args.finish_report_only.resolve())
    else:
        continuation(args.continuation.resolve())
