#!/usr/bin/env python3
"""User-requested fixed-build ON sequence after the already running mixed arm.

Replace ONLY the independent Python scheduling service. Preserve every native
process and frozen input. Validate/report mixed, run/validate/report the ON
sequence, then release the unchanged original Rocks/Splinter coordinator.
"""
import argparse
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
import run_reachable_5b as mixed

common, phases = mixed.common, mixed.transitions
require, command, digest = mixed.require, mixed.command, mixed.digest
show, ticks, utc, publish = mixed.show, mixed.ticks, mixed.utc, mixed.publish
CURRENT = pathlib.Path('/home/ubuntu/axiom-reachable-mixed-5b.20260925.dm_94u80')
OLD_QUEUE = 'axiom-ycsb-eval-static-reachable-queue-dm-94u80.service'
NATIVE_UNIT = 'axiom-ycsb-eval-static-reachable-5b-dm-94u80.service'
TEMPLATE = mixed.CAMPAIGN / 'runs/axiom-on-pycz0c0q'
FILES = ('runner.sh', 'static_validate.py', 'validate_phases.py', 'phase_progress.py',
         'check_phase_predecessor.py', *phases.SUPPORT)
EXPECTED = dict(service_pid='3707322', service_start_ticks='73509479',
                ycsb_pid='3707501', ycsb_start_ticks='73516453', wrapper_pid='3707498')


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def check_live_native():
    status = phases.check_phase_predecessor.fields(CURRENT / 'tracked-service.status')
    live = show(NATIVE_UNIT)
    require(status['unit'] == NATIVE_UNIT and status['state'] == 'RUNNING' and
            all(status.get(k) == v for k, v in EXPECTED.items()) and
            live['MainPID'] == EXPECTED['service_pid'] and live['ActiveState'] == 'active' and
            live['FreezerState'] == 'running', 'mixed native identity/state changed')
    for pid, start in (('service_pid', 'service_start_ticks'), ('ycsb_pid', 'ycsb_start_ticks')):
        require(ticks(EXPECTED[pid]) == EXPECTED[start], 'mixed PID reused')
    return live


def check_scheduler(config):
    live = show(OLD_QUEUE)
    require(live['MainPID'] == config['old_queue_pid'] == '3677512' and
            ticks(live['MainPID']) == config['old_queue_ticks'] and
            live['ActiveState'] == 'active' and live['FreezerState'] == 'running',
            'old scheduler identity/state changed')
    argv = pathlib.Path('/proc', live['MainPID'], 'cmdline').read_bytes().split(b'\0')
    require(argv[1:-1] == [b'-B', str(CURRENT / 'run_reachable_5b.py').encode(),
                          b'--continue', str(CURRENT).encode()], 'not the expected scheduler command')
    native = check_live_native()
    parent = mixed.coordinator(CURRENT, 'frozen')
    for other in (native, parent):
        require(live['ControlGroup'] and other['ControlGroup'] and
                live['ControlGroup'] != other['ControlGroup'] and
                not other['ControlGroup'].startswith(live['ControlGroup'] + '/'),
                'scheduler owns a benchmark or original launcher scope')
    members = pathlib.Path('/sys/fs/cgroup' + live['ControlGroup'], 'cgroup.procs').read_text().split()
    require(members == [live['MainPID']], 'scheduler has an unexpected child; retry the check')
    return live


def identity(root):
    cfg = json.loads((root / 'launch.json').read_text())
    require(root.resolve() == root and cfg['root'] == str(root) and
            cfg['candidate'] == 'reachable-sharing-on-sequence' and cfg['binary_sha256'] == mixed.SHA and
            cfg['predecessor'] == str(CURRENT) and cfg['old_queue'] == OLD_QUEUE and
            cfg['schedule'] == phases.transition_inputs.SCHEDULE and cfg['sharing'] is True and
            cfg['records'] == 5_000_000_000 and cfg['seed'] == phases.transition_inputs.SEED,
            'wrong follow-up identity')
    require(digest(root / 'ycsb') == mixed.SHA and
            digest(root / 'runner.sh') == digest(TEMPLATE / 'runner.sh'), 'binary/runner changed')
    command('sha256sum', '--check', '--quiet', 'queued-inputs.sha256', cwd=root)
    return cfg


def check_transfer(root):
    cfg = identity(root)
    receipt = json.loads((root / 'scheduler-transfer.json').read_text())
    require(receipt['state'] == 'TRANSFERRED' and receipt['old_unit'] == OLD_QUEUE and
            receipt['old_pid'] == cfg['old_queue_pid'] and
            receipt['old_ticks'] == cfg['old_queue_ticks'] and
            receipt['new_unit'] == cfg['queue_unit'] and receipt['native_terminated'] is False,
            'scheduler transfer not verified')
    require(show(OLD_QUEUE)['MainPID'] == '0' and show(OLD_QUEUE)['ActiveState'] == 'inactive' and
            not pathlib.Path('/proc', cfg['old_queue_pid']).exists(), 'old scheduler still active')
    mixed.coordinator(CURRENT, 'frozen')
    return cfg


def report_mixed(root):
    prior = phases.completed(CURRENT)
    require(prior['unit'] == NATIVE_UNIT and all(prior.get(k) == v for k, v in EXPECTED.items()),
            'wrong completed mixed predecessor')
    mixed.report(CURRENT)
    publish(CURRENT, 'COMPLETE', results=str(CURRENT / 'RESULTS.md'),
            transition_launcher_released=False, successor_queue=str(root),
            remaining='User requested fixed-build sharing-ON sequence before Rocks/Splinter')
    return prior


def launch_sequence(root, prior):
    cfg = check_transfer(root)
    require(shutil.disk_usage(root).free >= (1024 + 350) * 2**20, 'sequence and remaining queue evidence headroom')
    result = root / 'runs/axiom-on'
    result.mkdir(parents=True)
    for name in (*FILES, 'ycsb', 'qualified-result.json', 'qualified-sources.json', 'decision-record.md'):
        os.link(root / name, result / name)
    unit = cfg['arm_unit']
    env = dict(unit=unit, workload='T3', records='5000000000', sharing='true',
        expected_binary_sha256=mixed.SHA, implementation_version='V39-v10-close-reachable-routing',
        predecessor=str(CURRENT), prior_unit=prior['unit'], prior_service_pid=prior['service_pid'],
        prior_service_ticks=prior['service_start_ticks'], prior_ycsb_pid=prior['ycsb_pid'],
        prior_ycsb_ticks=prior['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    phases.freeze(result, 'predecessor.sha256', [CURRENT / n for n in
        ('tracked-service.status', 'input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256')])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        '--property=ExecStopPost=/usr/bin/bash ' + str(result / 'runner.sh') + ' --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    save(result / 'candidate.json', dict(root=str(result), unit=unit, engine='axiom', arm='axiom-on-reachable',
        binary_sha256=mixed.SHA, predecessor=str(CURRENT), argv=argv, sharing=True, records=5_000_000_000,
        schedule=cfg['schedule'], seed=cfg['seed'], no_stop_request=True))
    phases.freeze(result, 'input.sha256', [p for p in result.iterdir() if p.is_file()])
    command('bash', '-n', result / 'runner.sh')
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    subprocess.run(argv, check=True)
    return result


def report_sequence(root, result):
    cfg = check_transfer(root)
    terminal = phases.completed(result)
    require(terminal['unit'] == cfg['arm_unit'] and terminal['records'] == '5000000000' and
            terminal['workload_letter'] == 'T3' and terminal['cache_share_pipeline'] == 'true',
            'wrong completed sequence')
    for name in ('input.sha256', 'manifest.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=result)
    common.check_cache_mode(json.loads((result / 'shared-cache.json').read_text()), True)
    phases.report_phases.report(result, 'axiom-on-reachable')
    save(root / 'report-result.json', dict(state='PASS', result=str(result / 'RESULTS.md'),
        reference=str(TEMPLATE / 'RESULTS.md'), same_schedule=True,
        caveat='New routing fix; independent realized request streams/topology. One trial, no statistical or cache-only claim.'))


def release_original(root):
    check_transfer(root)
    require(command('stat', '-c', '%U:%G %a', '/dev/nvme2n1').strip() == 'root:disk 660',
            'raw permissions not restored')
    subprocess.run(['systemctl', '--user', 'thaw', mixed.COORDINATOR], check=True)
    mixed.coordinator(CURRENT, 'running')
    receipt = json.loads((CURRENT / 'launcher-hold.json').read_text())
    receipt.update(state='RELEASED', released_utc=utc(), regression_results=str(CURRENT / 'RESULTS.md'),
                   sequence_results=str(root / 'runs/axiom-on/RESULTS.md'), scheduler_transfer=str(root))
    (CURRENT / 'launcher-hold.json').write_text(json.dumps(receipt, indent=2) + '\n')
    publish(CURRENT, 'COMPLETE', results=str(CURRENT / 'RESULTS.md'),
            transition_launcher_released=True, successor_queue=str(root))


def continuation(root):
    cfg = identity(root)
    require(not (root / 'status.json').exists(), 'automatic restart forbidden')
    try:
        publish(root, 'WAITING_FOR_TRANSFER', benchmark_stop=False)
        while not (root / 'scheduler-transfer.json').exists():
            time.sleep(1)
        check_transfer(root)
        publish(root, 'WAITING_FOR_MIXED', predecessor=str(CURRENT), native_benchmark_held=False)
        while show(NATIVE_UNIT)['ActiveState'] in ('active', 'activating', 'deactivating'):
            mixed.coordinator(CURRENT, 'frozen')
            time.sleep(20)
        publish(root, 'REPORTING_MIXED', predecessor=str(CURRENT))
        prior = report_mixed(root)
        result = launch_sequence(root, prior)
        publish(root, 'RUNNING_SEQUENCE', result=str(result), unit=cfg['arm_unit'], sharing=True)
        while show(cfg['arm_unit'])['ActiveState'] in ('active', 'activating', 'deactivating'):
            mixed.coordinator(CURRENT, 'frozen')
            time.sleep(20)
        publish(root, 'REPORTING_SEQUENCE', result=str(result))
        report_sequence(root, result)
        release_original(root)
        publish(root, 'COMPLETE', results=str(result / 'RESULTS.md'), transition_launcher_released=True,
                remaining='Original Rocks/Splinter transition arms and parent evaluation')
    except BaseException as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False,
                launcher_release_requires_review=True)
        raise


def start():
    require(not (HERE / 'reachable-phases-launch.json').exists(), 'follow-up already requested')
    mixed.identity(CURRENT)
    require(json.loads((CURRENT / 'status.json').read_text())['state'] == 'RUNNING', 'mixed queue advanced')
    require(shutil.disk_usage('/home/ubuntu').free >= (1024 + 500) * 2**20, 'follow-up evidence headroom')
    old = show(OLD_QUEUE)
    cfg = dict(old_queue_pid=old['MainPID'], old_queue_ticks=ticks(old['MainPID']))
    check_scheduler(cfg)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-reachable-phases-on.20260925.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    for name in FILES:
        os.link(TEMPLATE / name, root / name)
    for source, name in ((CURRENT / 'ycsb', 'ycsb'), (CURRENT / 'qualified-result.json', 'qualified-result.json'),
                         (CURRENT / 'qualified-sources.json', 'qualified-sources.json')):
        os.link(source, root / name)
    for name in ('reachable_phases_followup.py', 'test_reachable_phases_followup.py'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'reachable-phases.md', root / 'decision-record.md')
    cfg.update(root=str(root), candidate='reachable-sharing-on-sequence', binary_sha256=mixed.SHA,
        predecessor=str(CURRENT), old_queue=OLD_QUEUE, records=5_000_000_000, sharing=True,
        schedule=phases.transition_inputs.SCHEDULE, seed=phases.transition_inputs.SEED,
        queue_unit='axiom-ycsb-eval-static-reachable-phases-queue-' + tag + '.service',
        arm_unit='axiom-ycsb-eval-static-reachable-phases-on-' + tag + '.service',
        authorization='User2026-09-25: After this, do a sharing-on run of the workload sequence.',
        native_stop_authorized=False)
    save(root / 'launch.json', cfg)
    dependencies = {pathlib.Path(m.__file__).resolve() for m in sys.modules.values()
        if getattr(m, '__file__', None) and str(m.__file__).startswith('/home/ubuntu/')}
    phases.freeze(root, 'queued-inputs.sha256', [p for p in root.iterdir() if p.is_file()] + sorted(dependencies))
    identity(root)
    command('bash', '-n', root / 'runner.sh')
    save(HERE / 'reachable-phases-launch.json', cfg)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + cfg['queue_unit'],
        '--property=Type=exec', '--property=KillMode=control-group', sys.executable, '-B',
        str(root / 'reachable_phases_followup.py'), '--continue', str(root)], check=True)
    for _ in range(100):
        if (root / 'status.json').exists():
            break
        time.sleep(.1)
    require(json.loads((root / 'status.json').read_text())['state'] == 'WAITING_FOR_TRANSFER', 'new scheduler not ready')
    check_scheduler(cfg)
    receipt = dict(state='REQUESTED', utc=utc(), old_unit=OLD_QUEUE, old_pid=cfg['old_queue_pid'],
        old_ticks=cfg['old_queue_ticks'], new_unit=cfg['queue_unit'], native_terminated=False,
        reason=cfg['authorization'], native_identity=EXPECTED)
    save(root / 'scheduler-transfer-request.json', receipt)
    # This is ONLY the standalone scheduler PID/scope verified above, never the
    # native arm or the original coordinator. No benchmark stop request exists.
    subprocess.run(['systemctl', '--user', 'stop', OLD_QUEUE], check=True)
    require(show(OLD_QUEUE)['MainPID'] == '0' and show(OLD_QUEUE)['ActiveState'] == 'inactive' and
            not pathlib.Path('/proc', cfg['old_queue_pid']).exists(), 'old scheduler did not exit')
    check_live_native()
    mixed.coordinator(CURRENT, 'frozen')
    receipt.update(state='TRANSFERRED', completed_utc=utc())
    save(CURRENT / 'scheduler-transfer.json', dict(receipt, successor_root=str(root)))
    save(root / 'scheduler-transfer.ready.json', receipt)
    os.rename(root / 'scheduler-transfer.ready.json', root / 'scheduler-transfer.json')
    print(json.dumps(cfg, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch:
        start()
    else:
        continuation(args.resume.resolve())
