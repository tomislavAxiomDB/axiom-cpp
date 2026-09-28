#!/usr/bin/env python3
"""Serial, tracked target3 arms. Failed gates halt, never silently retry/stop."""
import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

import build_phases
import transition_inputs
import check_phase_predecessor
import report_phases

HERE = pathlib.Path(__file__).resolve().parent
REPO = build_phases.REPO
F_ROOT = build_phases.F_ROOT
ORDER = ['axiom-on', 'axiom-off', 'rocks', 'splinter']
SUPPORT = ('verify_cache_mode.py', 'verify_full_cache.py', 'verify_fold_policy.py',
           'verify_workspace.py', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh')


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def command(*args, cwd=None):
    return subprocess.run(list(map(str, args)), cwd=cwd, check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout


def freeze(root, name, paths):
    with (root / name).open('x') as out:
        for path in paths:
            out.write(build_phases.digest(path) + '  ' + str(path) + '\n')


def publish(root, state, **values):
    data = dict(utc=utc(), state=state, parent_evaluation_complete=False, **values)
    temp = root / 'status.next.json'
    temp.write_text(json.dumps(data, indent=2) + '\n')
    os.replace(temp, root / 'status.json')


def completed(root):
    s = check_phase_predecessor.fields(root / 'tracked-service.status')
    assert s['state'] == 'EXITED' and s['exit'] == '0' and s['validation'] == 'PASS'
    assert s['permission_restore'] == 'PASS'
    assert command('systemctl', '--user', 'show', s['unit'], '-p', 'MainPID', '--value').strip() == '0'
    assert command('systemctl', '--user', 'show', s['unit'], '-p', 'ActiveState', '--value').strip() == 'inactive'
    for name in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        assert s[name].isdigit() and not pathlib.Path('/proc', s[name]).exists()
    command('sha256sum', '--check', '--quiet', 'completed-results.sha256', cwd=root)
    return s


def splinter_launch_environment(build_result, runner, disk_bytes):
    # Preparation, engine and validator must agree before a service can start.
    assert type(disk_bytes) is int and 0 < disk_bytes <= 2199023255552, 'unauthorized raw extent'
    capacities = re.findall(r'^capacity=([0-9]+)$', runner, re.MULTILINE)
    assert capacities == [str(disk_bytes)], 'runner/preparation capacity mismatch'
    return dict(discard_bytes=str(disk_bytes),
                expected_library_sha256=build_result['binaries']['libsplinterdb.so'])


def launch_arm(root, build, name, previous, support_root=None,
               splinter_disk_bytes=1211180777472):
    assert name in ORDER
    assert shutil.disk_usage(root).free >= (1024 + 150) * 2**20, 'next-arm evidence headroom'
    prior = completed(previous)
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    build_result = json.loads((build / 'build-result.json').read_text())
    assert json.loads((build / 'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=build)
    engine = name.split('-')[0]
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    result = root / 'runs' / (name + '-' + tag)
    result.mkdir()
    unit = 'axiom-ycsb-eval-static-phases-' + tag + '-' + name + '.service'
    # New studies can freeze explicitly qualified helper revisions without
    # editing the historical, hardlinked F-on files. Defaults stay unchanged.
    helper_root = F_ROOT / 'runs/F-on' if support_root is None else pathlib.Path(support_root)
    for file in SUPPORT:
        os.link(helper_root / file, result / file)
    os.link(F_ROOT / 'runs/F-on/validate.py', result / 'static_validate.py')
    for file in ('validate_phases.py', 'phase_progress.py', 'check_phase_predecessor.py'):
        os.link(root / file, result / file)
    os.link(build / 'bin' / engine, result / 'ycsb')
    os.link(build / 'qualification-result.json', result / 'qualification-result.json')
    freeze(result, 'qualification.sha256', [result / 'qualification-result.json'])
    text = {'axiom': transition_inputs.axiom_runner, 'splinter': transition_inputs.splinter_runner,
            'rocks': lambda: transition_inputs.rocks_runner(root)}[engine]()
    (result / 'runner.sh').write_text(text)
    shutil.copy2(root / 'TRANSITIONS.md', result / 'decision-record.md')
    identity = dict(root=str(previous), **{k: prior[k] for k in
        ('unit', 'service_pid', 'service_start_ticks', 'ycsb_pid', 'ycsb_start_ticks', 'wrapper_pid')})
    (result / 'predecessor-identity.json').write_text(json.dumps(identity, indent=2))
    freeze(result, 'predecessor.sha256', [previous / 'tracked-service.status', previous / 'completed-results.sha256'])
    env = dict(unit=unit, workload='T3', records='5000000000', sharing=str(name == 'axiom-on').lower(),
               expected_binary_sha256=build_result['binaries'][engine], predecessor=str(previous),
               prior_unit=prior['unit'], prior_service_pid=prior['service_pid'],
               prior_service_ticks=prior['service_start_ticks'], prior_ycsb_pid=prior['ycsb_pid'],
               prior_ycsb_ticks=prior['ycsb_start_ticks'], prior_wrapper_pid=prior['wrapper_pid'],
               predecessor_terminal_kind='completed', campaign_root=str(result))
    extra_args = []
    post_args = []
    if engine == 'splinter':
        env.update(splinter_launch_environment(build_result, text, splinter_disk_bytes))
        os.link(build / 'bin/libsplinterdb.so', result / 'libsplinterdb.so')
        os.link(pathlib.Path('/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed/workload.properties'),
                result / 'workload.properties')
    elif engine == 'rocks':
        old = pathlib.Path('/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S')
        for file in ('workload.properties', 'sample_process_rss.sh'):
            os.link(old / file, result / file)
        launch = dict(engine='rocks', workload_letter='T3', records='5000000000', operations='0',
                      unit=unit, result_dir=str(result), predecessor_status=str(previous / 'tracked-service.status'),
                      data_dir='/mnt/nvme1/axiom-5b-af64-data.' + result.name + '/db')
        (result / 'launch.env').write_text(''.join(f'{k}={v}\n' for k, v in launch.items()))
        extra_args = [str(result), unit]
        post_args = [str(result), unit]
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
            '--property=LimitNOFILE=1048576',
            '--property=ExecStopPost=/usr/bin/bash ' + str(result / 'runner.sh') + ' --restore-after-stop' +
            ''.join(' ' + x for x in post_args),
            '/usr/bin/bash', str(result / 'runner.sh'), '--inside', *extra_args]
    candidate = dict(root=str(result), unit=unit, engine=engine, arm=name, predecessor=str(previous),
                     binary_sha256=build_result['binaries'][engine], argv=argv, no_stop_request=True,
                     schedule=transition_inputs.SCHEDULE, seed=transition_inputs.SEED)
    (result / 'candidate.json').write_text(json.dumps(candidate, indent=2))
    inputs = [p for p in result.iterdir() if p.is_file()]
    freeze(result, 'input.sha256', inputs)
    if engine == 'rocks':
        freeze(result, 'manifest.sha256', inputs)
    command('bash', '-n', result / 'runner.sh')
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    subprocess.run(argv, check=True)
    return result, candidate


def wait_inactive(root, unit):
    # No timeout or automatic stop: long cleanup is an observed outcome.
    while True:
        state = command('systemctl', '--user', 'show', unit, '-p', 'ActiveState', '--value').strip()
        if state in ('inactive', 'failed'):
            break
        time.sleep(30)
    completed(root)


def continuation(root):
    assert not (root / 'status.json').exists(), 'automatic restart is forbidden'
    config = json.loads((root / 'launch.json').read_text())
    assert config['root'] == str(root) and config['order'] == ORDER
    build = pathlib.Path(config['build'])
    previous = F_ROOT / 'runs/F-on'
    try:
        reports = []
        for name in ORDER:
            result, candidate = launch_arm(root, build, name, previous)
            publish(root, 'RUNNING', arm=name, active=candidate)
            wait_inactive(result, candidate['unit'])
            publish(root, 'REPORTING', arm=name, result=str(result))
            reports.append(report_phases.report(result, name))
            previous = result
        report_phases.comparison(root, reports)
        publish(root, 'TRANSITIONS_COMPLETE', results=str(root / 'RESULTS.md'),
                requested_initial_sequence_complete=True,
                remaining='longer/burst/moving-locality schedules and broader evaluation plan')
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start(build):
    assert not (HERE / 'transition-launch.json').exists(), 'campaign already has a tracked launch'
    build_phases.no_measurement()
    completed(F_ROOT / 'runs/F-on')
    assert json.loads((build / 'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=build)
    assert shutil.disk_usage('/home/ubuntu').free >= (1024 + 450) * 2**20, 'four-arm evidence headroom'
    assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-continuous-phases.20260925.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-phases-' + tag + '.service'
    (root / 'runs').mkdir()
    for name in ('transition_campaign.py', 'transition_inputs.py', 'check_phase_predecessor.py',
                 'validate_phases.py', 'report_phases.py', 'phase_progress.py', 'build_phases.py', 'TRANSITIONS.md'):
        shutil.copy2(HERE / name, root / name)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group',
            sys.executable, '-B', str(root / 'transition_campaign.py'), '--continue', str(root)]
    config = dict(root=str(root), tag=tag, unit=unit, order=ORDER, build=str(build),
                  predecessor=str(F_ROOT / 'runs/F-on'), argv=argv, no_stop_request=True,
                  authorization='User: finish F sharing comparison, then continuous transitions at 5B')
    (root / 'launch.json').write_text(json.dumps(config, indent=2) + '\n')
    freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    with (HERE / 'transition-launch.json').open('x') as out:
        out.write(json.dumps(config, indent=2) + '\n')
    subprocess.run(argv, check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    group = p.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', type=pathlib.Path, metavar='QUALIFIED_BUILD')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = p.parse_args()
    if args.launch:
        start(args.launch.resolve())
    else:
        continuation(args.resume.resolve())
