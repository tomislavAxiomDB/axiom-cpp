#!/usr/bin/env python3
"""One requested 5B + 1B mixed regression, interposed without stopping an arm.

Freeze only the existing launcher, await its independent OFF arm, run the
qualified candidate, validate/report it, then release the unchanged launcher.
No native benchmark freeze, termination, automatic retry, or engine rebuild.
"""
import argparse
import datetime
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260925-f-and-transitions')
sys.path.insert(0, str(HERE))
import f_campaign as common
import transition_campaign as transitions
import qualify_reachable

REPO = common.REPO
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-reachable-gates.20260925.149ge8pz')
CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q')
PREVIOUS = CAMPAIGN / 'runs/axiom-off-pycz0c0q'
TEMPLATE = common.INITIAL
REFERENCE = pathlib.Path('/home/ubuntu/axiom-pressure-m1-5b.20260924.ddn7her8')
COORDINATOR = 'axiom-ycsb-eval-static-phases-pycz0c0q.service'
PREVIOUS_UNIT = 'axiom-ycsb-eval-static-phases-pycz0c0q-axiom-off.service'
SHA = '26bc29542b356a4e89c629e15d366f2c9af713bb28b464cea9a6ffd0372e39e6'
ARM = dict(workload='M1', records=5_000_000_000, operations=1_000_000_000, sharing=True)
FILES = ('runner.sh', 'validate.py', 'verify_cache_mode.py', 'verify_full_cache.py',
         'verify_fold_policy.py', 'verify_workspace.py', 'sample_process_system_io.sh',
         'stop_tracked_ycsb_run.sh', 'progress.py')
require, command, digest = common.require, common.command, common.digest
support, reports, finish = common.support, common.reports, common.finish


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def show(unit):
    text = command('systemctl', '--user', 'show', unit, '-p', 'MainPID',
                   '-p', 'ActiveState', '-p', 'FreezerState', '-p', 'ControlGroup')
    return dict(line.split('=', 1) for line in text.splitlines())


def ticks(pid):
    return pathlib.Path('/proc', str(pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]


def publish(root, state, **extra):
    data = dict(utc=utc(), state=state, parent_evaluation_complete=False, **extra)
    temporary = root / 'status.next.json'
    temporary.write_text(json.dumps(data, indent=2) + '\n')
    os.replace(temporary, root / 'status.json')


def coordinator(root, state):
    config = json.loads((root / 'candidate.json').read_text())
    live = show(COORDINATOR)
    require(live['MainPID'] == config['coordinator_pid'] == '3560768' and
            ticks(live['MainPID']) == config['coordinator_ticks'] and
            live['ActiveState'] == 'active' and live['FreezerState'] == state,
            'coordinator identity or hold changed')
    return live


def identity(root):
    config = json.loads((root / 'candidate.json').read_text())
    require(root.resolve() == root and config['root'] == str(root) and
            config['candidate'] == 'reachable-routing-5b' and
            config['binary_sha256'] == SHA and config['predecessor'] == str(PREVIOUS) and
            config['qualification_only'] is False and config['sharing'] is True and
            all(config.get(k) == v for k, v in ARM.items()), 'wrong regression identity')
    require(config['unit'].startswith('axiom-ycsb-eval-static-reachable-5b-') and
            config['unit'].endswith('.service'), 'wrong regression service')
    require(digest(root / 'ycsb') == SHA and digest(root / 'runner.sh') == digest(TEMPLATE / 'runner.sh'),
            'qualified binary or runner changed')
    command('sha256sum', '--check', '--quiet', 'queued-inputs.sha256', cwd=root)
    return config


def report(root):
    config = identity(root)
    common.campaign.SHA = SHA
    common.campaign.verify_completed(root, config['unit'], ARM)
    observation = common.close_check.close_observation((root / 'run.log').read_text())
    require(observation['optional_admissions_after_close'] == 0, 'new optional work during close')
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=True)
    reports.check_report_inputs(ARM, analysis)
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root / 'shared-cache.json').read_text())
    common.check_cache_mode(shared, True)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=REFERENCE)
    baseline = json.loads((REFERENCE / 'standalone-analysis.json').read_text())
    reports.check_report_inputs(ARM, baseline)
    text = reports.report_text('Reachable routing: 5B mixed regression', ARM, analysis,
                               sharing, shared, topology, widths)
    text += ('\nExisting reference: ' + str(REFERENCE) +
        '\nSame workload, clients, memory, FPR and WAL settings. The reference predates '
        'the close-admission correction and opt-in continuous-phase harness; this run '
        'uses the qualified new binary in its static default mode. Independent request '
        'streams and realized topology; this is not a paired-seed isolated ablation or '
        'statistical proof of a performance change. No new control was run. Runtime '
        'error/scan-decoding checks are not exhaustive verification of all 5B values; '
        'the separate directed content/reopen gates provide that small-state coverage.\n')
    rows = [(label, baseline['metrics'][key], analysis['metrics'][key]) for label, key in (
        ('Load inserts/s', 'Load throughput(ops/sec)'), ('Mixed tx/s', 'Run throughput(ops/sec)'),
        ('Cleanup seconds', 'Run cleanup(sec)'))]
    rows += [(label, baseline[key], analysis[key]) for label, key in (
        ('Mixed including cleanup tx/s', 'throughput_including_cleanup_ops_s'),
        ('RSS HWM GiB', 'peak_process_RSS_GiB'), ('Workload CPU us/tx', 'workload_cpu_us_per_operation'))]
    text += '\n| Metric | Existing reference | Candidate |\n|---|---:|---:|\n'
    text += '\n'.join(f'| {label} | {old:,.6f} | {new:,.6f} |' for label, old, new in rows) + '\n'
    text += '\nClose check:\n```json\n' + json.dumps(observation, indent=2) + '\n```\n'
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing),
        ('close-admission.json', observation)):
        reports.save_json(root / name, value)
        artifacts.append(root / name)
    reports.immutable(root / 'RESULTS.md', text.encode())
    artifacts.append(root / 'RESULTS.md')
    support.freeze(root, 'analysis-results.sha256', artifacts)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root)


def launch_after_predecessor(root):
    config = identity(root)
    coordinator(root, 'frozen')
    old = transitions.completed(PREVIOUS)
    require(old['unit'] == PREVIOUS_UNIT and old['service_pid'] == '3654697' and
            old['service_start_ticks'] == '73209128' and old['ycsb_pid'] == '3654974' and
            old['ycsb_start_ticks'] == '73216099' and old['wrapper_pid'] == '3654971',
            'wrong completed transition predecessor')
    require(shutil.disk_usage(root).free >= (1024 + 450) * 2**20, 'regression and remaining queue evidence headroom')
    env = dict(unit=config['unit'], workload='M1', records='5000000000', sharing='true',
        expected_binary_sha256=SHA, implementation_version='V39-v10-close-reachable-routing',
        predecessor=str(PREVIOUS), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    support.freeze(root, 'predecessor.sha256', [PREVIOUS / name for name in
        ('tracked-service.status', 'input.sha256', 'manifest.sha256', 'completed-results.sha256')])
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file() and
        p.name not in ('status.json', 'launcher-hold.json')])
    command('bash', '-n', root / 'runner.sh')
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    subprocess.run(config['argv'], check=True)
    publish(root, 'RUNNING', unit=config['unit'], no_stop_request=True)


def continuation(root):
    config = identity(root)
    require(not (root / 'status.json').exists(), 'automatic restart forbidden')
    try:
        coordinator(root, 'frozen')
        publish(root, 'WAITING_FOR_PREDECESSOR', predecessor=str(PREVIOUS),
                native_benchmark_held=False, next='fresh 5B + 1B mixed on fixed candidate')
        while show(PREVIOUS_UNIT)['ActiveState'] in ('active', 'activating', 'deactivating'):
            coordinator(root, 'frozen')
            time.sleep(20)
        launch_after_predecessor(root)
        while show(config['unit'])['ActiveState'] in ('active', 'activating', 'deactivating'):
            coordinator(root, 'frozen')
            time.sleep(20)
        publish(root, 'REPORTING', unit=config['unit'])
        report(root)
        # The interposed raw-device owner is now validated, inactive and restored.
        # Remaining comparison arms retain their own frozen inputs/predecessors.
        coordinator(root, 'frozen')
        require(command('stat', '-c', '%U:%G %a', '/dev/nvme2n1').strip() == 'root:disk 660',
                'raw permissions not restored')
        subprocess.run(['systemctl', '--user', 'thaw', COORDINATOR], check=True)
        coordinator(root, 'running')
        receipt = json.loads((root / 'launcher-hold.json').read_text())
        receipt.update(state='RELEASED', released_utc=utc(), regression_results=str(root / 'RESULTS.md'))
        (root / 'launcher-hold.json').write_text(json.dumps(receipt, indent=2) + '\n')
        publish(root, 'COMPLETE', results=str(root / 'RESULTS.md'),
                transition_launcher_released=True, remaining='Rocks/Splinter transition arms and parent plan')
    except BaseException as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False,
                launcher_release_requires_review=True)
        raise


def start():
    require(not (HERE / 'reachable-5b-launch.json').exists(), 'regression already queued')
    require(json.loads((QUALIFIED / 'result.json').read_text())['state'] == 'PASS' and
            json.loads((QUALIFIED / 'sanitizers/result.json').read_text())['state'] == 'PASS',
            'qualification incomplete')
    require(qualify_reachable.source_hashes() == json.loads((QUALIFIED / 'source-hashes.json').read_text()),
            'candidate sources changed since gates')
    require(digest(QUALIFIED / 'bin/ycsb') == SHA, 'qualified candidate changed')
    state = json.loads((CAMPAIGN / 'status.json').read_text())
    require(state['state'] == 'RUNNING' and state['arm'] == 'axiom-off' and
            state['active']['unit'] == PREVIOUS_UNIT, 'transition queue advanced')
    parent, child = show(COORDINATOR), show(PREVIOUS_UNIT)
    require(parent['MainPID'] == '3560768' and child['MainPID'] == '3654697' and
            parent['ActiveState'] == child['ActiveState'] == 'active' and
            parent['FreezerState'] == child['FreezerState'] == 'running', 'wrong live owners')
    require(parent['ControlGroup'] != child['ControlGroup'] and
            not child['ControlGroup'].startswith(parent['ControlGroup'] + '/'), 'benchmark shares launcher scope')
    require(shutil.disk_usage('/home/ubuntu').free >= (1024 + 500) * 2**20, 'queue evidence headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-reachable-mixed-5b.20260925.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-reachable-5b-' + tag + '.service'
    queue_unit = 'axiom-ycsb-eval-static-reachable-queue-' + tag + '.service'
    for name in FILES:
        os.link(TEMPLATE / name, root / name)
    os.link(QUALIFIED / 'bin/ycsb', root / 'ycsb')
    for source, name in ((QUALIFIED / 'result.json', 'qualified-result.json'),
        (QUALIFIED / 'source-hashes.json', 'qualified-sources.json'),
        (QUALIFIED / 'sanitizers/result.json', 'sanitizers-result.json'),
        (HERE / 'reachable-5b.md', 'decision-record.md'),
        (HERE / 'run_reachable_5b.py', 'run_reachable_5b.py')):
        shutil.copy2(source, root / name)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        '--property=ExecStopPost=/usr/bin/bash ' + str(root / 'runner.sh') + ' --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    config = dict(root=str(root), candidate='reachable-routing-5b', unit=unit, queue_unit=queue_unit,
        binary_sha256=SHA, predecessor=str(PREVIOUS), qualification_only=False,
        coordinator_pid=parent['MainPID'], coordinator_ticks=ticks(parent['MainPID']),
        argv=argv, no_stop_request=True, **ARM)
    (root / 'candidate.json').write_text(json.dumps(config, indent=2) + '\n')
    # Freeze all imported local Python dependencies as well as run-local inputs.
    dependencies = {pathlib.Path(m.__file__).resolve() for m in sys.modules.values()
                    if getattr(m, '__file__', None) and str(m.__file__).startswith('/home/ubuntu/')}
    support.freeze(root, 'queued-inputs.sha256',
                   [p for p in root.iterdir() if p.is_file()] + sorted(dependencies))
    identity(root)
    command('bash', '-n', root / 'runner.sh')
    receipt = dict(state='REQUESTED', utc=utc(), coordinator=COORDINATOR,
        coordinator_pid=parent['MainPID'], child_unit=PREVIOUS_UNIT,
        child_pid=child['MainPID'], native_benchmark_held=False,
        reason='User requested actual 5B mixed regression of the reachable-routing fix.')
    (root / 'launcher-hold.json').write_text(json.dumps(receipt, indent=2) + '\n')
    subprocess.run(['systemctl', '--user', 'freeze', COORDINATOR], check=True)
    try:
        coordinator(root, 'frozen')
        require(show(PREVIOUS_UNIT)['FreezerState'] == 'running', 'benchmark unexpectedly held')
        receipt['state'] = 'HELD'
        (root / 'launcher-hold.json').write_text(json.dumps(receipt, indent=2) + '\n')
        subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + queue_unit,
            '--property=Type=exec', '--property=KillMode=control-group', sys.executable, '-B',
            str(root / 'run_reachable_5b.py'), '--continue', str(root)], check=True)
    except BaseException:
        subprocess.run(['systemctl', '--user', 'thaw', COORDINATOR], check=True)
        raise
    with (HERE / 'reachable-5b-launch.json').open('x') as out:
        json.dump(config, out, indent=2)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    group.add_argument('--report', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch:
        start()
    elif args.resume:
        continuation(args.resume.resolve())
    else:
        report(args.report.resolve())
