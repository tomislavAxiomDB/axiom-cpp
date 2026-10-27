#!/usr/bin/env python3
"""Tracked A-F sequence and identity-bound pause/stop requests; never retries."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import fcntl
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
sys.dont_write_bytecode = True
import validate_plan as guard

P = Path(__file__).resolve().parent
D = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
UNIT = 'axiom-ycsb-eval-static-v32-full5b-sequence.service'
STOP_GUARD = '/home/ubuntu/axiom-pressure-service/bench/stop_tracked_ycsb_run.sh'
interrupted = None


def utc():
    return datetime.now(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def save(path, value):
    tmp = path.with_name(path.name + '.tmp')
    tmp.write_text(json.dumps(value, indent=2) + '\n')
    tmp.replace(path)


def read_if(path):
    return guard.read(path) if path.exists() else None


def ticks(pid):
    return int((Path('/proc') / str(pid) / 'stat').read_text().rsplit(')', 1)[1].split()[19])


def service(unit):
    text = subprocess.check_output(['systemctl', '--user', 'show', unit,
        '-p', 'MainPID', '-p', 'ActiveState', '-p', 'Result', '-p', 'ExecMainStatus'], text=True)
    return dict(line.split('=', 1) for line in text.splitlines() if '=' in line)


@contextmanager
def transition_lock():
    with (P / 'transition.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield


def record(state):
    state['utc'] = utc()
    save(P / 'series-status.json', state)


def preserve_progress(event):
    """Caller holds transition_lock; copy small receipts, never inspect archives."""
    assert D.is_dir(), 'preserved results directory is unavailable'
    snapshot = D / 'v32-full5b-history' / event
    snapshot.mkdir(parents=True, exist_ok=True)
    reports = ('comparison.json','comparison.csv','comparison.txt','tx-comparison.csv')
    if event.startswith('after-') or event == 'final-pass':
        assert all((P / name).is_file() for name in reports), 'completed report files are missing'
    files = {}; absent = []
    for name in ('comparison.json','comparison.csv','comparison.txt','tx-comparison.csv',
                 'series-status.json','tracked-service.status','control-request.json','control-result.json'):
        source = P / name
        if not source.exists():
            absent.append(name)
            continue
        data = source.read_bytes()
        for target in (snapshot / name, D / ('v32-full5b-' + name)):
            tmp = target.with_name(target.name + '.tmp.' + str(os.getpid()))
            tmp.write_bytes(data)
            tmp.replace(target)
        files[name] = {'sha256': hashlib.sha256(data).hexdigest(), 'bytes':len(data)}
    receipt = {'state':'PRESERVED','event':event,'utc':utc(),'source':str(P),
               'snapshot':str(snapshot),'files':files,'absent':absent}
    save(snapshot / 'export.json', receipt)
    save(D / 'v32-full5b-export.json', receipt)
    return receipt


def control_for(identity):
    request = read_if(P / 'control-request.json')
    if request:
        assert request['coordinator'] == identity, 'control request belongs to another coordinator launch'
        assert identity['started_utc'] <= request['requested_utc'], 'stale control request'
        assert request['action'] in ('PAUSE', 'STOP')
    return request


class Halt(Exception):
    def __init__(self, state, reason):
        self.state, self.reason = state, reason


def check_advance(identity):
    if interrupted:
        raise Halt('STOPPED', interrupted)
    request = control_for(identity)
    if request:
        raise Halt('PAUSED' if request['action'] == 'PAUSE' else 'STOPPED', request)


def active_identity(name):
    packet = P / name
    result = read_if(packet / 'run-status.json') or {}
    active = {'name': name, 'unit': 'axiom-ycsb-eval-static-' + name + '-pipeline-profile-v32-full5b.service',
              'tracked_status': str(packet / 'tracked-service.status')}
    for key in ('controller_pid', 'started_utc', 'state'):
        if key in result:
            active[key] = result[key]
    pid = result.get('controller_pid')
    if pid and service(active['unit']).get('MainPID') == str(pid):
        try:
            active['controller_start_ticks'] = ticks(pid)
        except FileNotFoundError:
            pass
    for prefix, key in (('', 'native'), ('reopen-', 'reopen')):
        identity = read_if(packet / (prefix + 'native-identity.json'))
        if identity:
            active[key] = identity
    return active


def launch_arm(name):
    command = guard.read(P / 'commands.json')['launch_one_arm'][name]
    subprocess.run(command, check=True)


def await_arm(name, state):
    began = time.monotonic()
    while True:
        with transition_lock():
            state['active'].update(active_identity(name))
            request = control_for(state['coordinator'])
            if interrupted or (request and request['action'] == 'STOP'):
                raise Halt('STOPPED', interrupted or request)
            if request:
                state['pause_pending'] = request
            record(state)
        result = read_if(P / name / 'run-status.json') or {}
        live = service(state['active']['unit'])
        if result.get('state') == 'FAILED':
            raise RuntimeError(name + ' failed: ' + str(result.get('error')))
        if live.get('ActiveState') in ('inactive', 'failed') and live.get('MainPID') == '0':
            assert live.get('ActiveState') == 'inactive' and live.get('Result') == 'success', (name, live)
            assert live.get('ExecMainStatus') == '0' and result.get('state') == 'PASS', (name, live, result)
            return
        assert result or time.monotonic() - began < 60, 'arm controller did not initialize'
        time.sleep(2)


def verify_packet():
    manifest = guard.read(P / 'manifest.json')
    assert manifest['automatic_advancement'] is True
    for name, sha in manifest['files'].items():
        assert guard.digest(P / name) == sha, 'staged campaign file changed: ' + name


def run_sequence():
    with (P / 'coordinator.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        assert not (P / 'series-status.json').exists(), 'preserve existing campaign; no implicit resume/retry'
        assert not (P / 'control-request.json').exists(), 'unconsumed control request'
        identity = {'unit': UNIT, 'pid': os.getpid(), 'start_ticks': ticks(os.getpid()), 'started_utc': utc()}
        assert service(UNIT)['MainPID'] == str(os.getpid()), 'run under the documented tracked coordinator unit'
        state = {'state': 'CHECKING', 'coordinator': identity, 'completed': [], 'active': None, 'history': []}
        tracked = P / 'tracked-service.status'
        with tracked.open('x') as out:
            out.write(f"state=RUNNING\nunit={UNIT}\nservice_pid={identity['pid']}\nstarted_utc={identity['started_utc']}\nresult_dir={P}\nservice_scope=user\n")
        try:
            with transition_lock():
                record(state)
            order = guard.read(P / 'plan.json')['order']
            for name in order:
                guard.validate_plan(name)
                assert not (P / name / 'tracked-service.status').exists(), 'arm already exists: ' + name
            verify_packet()
            guard.verify_references()
            guard.validate_predecessor()
            for name in order:
                guard.validate_arm_predecessor(name)
                with transition_lock():
                    check_advance(identity)
                    state.update(state='RUNNING', active={'name': name,
                        'unit': 'axiom-ycsb-eval-static-' + name + '-pipeline-profile-v32-full5b.service',
                        'launch_requested_utc': utc()})
                    record(state)
                    launch_arm(name)
                    state['active'].update(active_identity(name))
                    record(state)
                await_arm(name, state)
                guard.validate_completed_arm(name)
                with transition_lock():
                    state['completed'].append(name)
                    state['history'].append(state['active'])
                    state['active'] = None
                    record(state)
                # Comparison generation reads completed receipts only, after the
                # arm is inactive. It does not build or start another experiment.
                from report import write_report
                with transition_lock():
                    write_report(require_complete=False)
                    preserve_progress('after-' + name)
                    check_advance(identity)
            with transition_lock():
                check_advance(identity)
                from report import write_report
                write_report(require_complete=True)
                state['state'] = 'PASS'
                record(state)
        except Halt as halt:
            state.update(state=halt.state, halt_reason=halt.reason)
            with transition_lock():
                record(state)
        except BaseException as error:
            state.update(state='FAILED', error=repr(error))
            with transition_lock():
                record(state)
            raise
        finally:
            with tracked.open('a') as out:
                out.write('state=' + ('EXITED' if state['state'] == 'PASS' else state['state']) + '\nfinished_utc=' + utc() + '\n')
            try:
                with transition_lock():
                    preserve_progress('final-' + state['state'].lower())
            except BaseException as error:
                state.update(state='FAILED', preservation_error=repr(error))
                with transition_lock():
                    record(state)
                with tracked.open('a') as out:
                    out.write('state=FAILED\npreservation_error=' + repr(error) + '\n')
                raise


def request_control(action, pid, start_ticks, requested_utc, arm=None, arm_pid=None):
    # This command creates a durable no-successor request before attempting any
    # child stop. The transition lock serializes that request with child launch.
    datetime.strptime(requested_utc, '%Y-%m-%dT%H:%M:%SZ')
    assert action in ('PAUSE', 'STOP')
    if action == 'STOP':
        assert arm in guard.read(P / 'plan.json')['order'] and arm_pid and arm_pid > 0
    with transition_lock():
        state = guard.read(P / 'series-status.json'); identity = state['coordinator']
        assert identity['unit'] == UNIT and identity['pid'] == pid and identity['start_ticks'] == start_ticks
        assert identity['started_utc'] <= requested_utc <= utc(), 'request predates launch or lies in the future'
        assert ticks(pid) == start_ticks and service(UNIT)['MainPID'] == str(pid), 'coordinator identity is not active'
        assert state['state'] in ('CHECKING', 'RUNNING'), 'coordinator is not running'
        previous = read_if(P / 'control-request.json')
        if previous:
            assert previous['coordinator'] == identity and previous['action'] == 'PAUSE' and action == 'STOP', 'only an explicit pause-to-stop escalation is allowed'
            assert previous['requested_utc'] <= requested_utc
        request = {'action': action, 'coordinator': identity, 'requested_utc': requested_utc,
                   'recorded_utc': utc(), 'active_at_request': state['active']}
        if previous:
            request['prior_request'] = previous
        if action == 'STOP':
            request['stop_target'] = {'name': arm, 'controller_pid': arm_pid,
                'unit': 'axiom-ycsb-eval-static-' + arm + '-pipeline-profile-v32-full5b.service'}
        save(P / 'control-request.json', request)
    if action == 'STOP':
        target = request['stop_target']
        command = [STOP_GUARD, str(P / arm / 'tracked-service.status'), target['unit'], str(arm_pid), requested_utc]
        result = subprocess.run(command, capture_output=True, text=True)
        receipt = {'state': 'PASS' if result.returncode == 0 else 'REFUSED_OR_FAILED', 'request': request,
                   'command': command, 'returncode': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr}
        with transition_lock():
            save(P / 'control-result.json', receipt)
            preserve_progress('control-stop')
        if result.returncode:
            raise RuntimeError('exact child stop failed/refused; durable coordinator halt remains in force; see control-result.json')
    else:
        with transition_lock():
            save(P / 'control-result.json', {'state':'PASS','request':request})
            preserve_progress('control-pause')
    print(json.dumps(request, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('run')
    control = sub.add_parser('control')
    control.add_argument('action', choices=['pause', 'stop'])
    control.add_argument('--coordinator-pid', type=int, required=True)
    control.add_argument('--coordinator-start-ticks', type=int, required=True)
    control.add_argument('--request-utc', required=True)
    control.add_argument('--arm', choices=['a5b','b5b','c5b','d5b','e5b','f5b'])
    control.add_argument('--arm-controller-pid', type=int)
    args = parser.parse_args()
    if args.command == 'run':
        def signal_received(signum, frame):
            global interrupted
            interrupted = {'signal': signum, 'received_utc': utc(), 'note': 'No successor; active child is independently tracked. Use control stop to stop that exact child.'}
        signal.signal(signal.SIGTERM, signal_received)
        signal.signal(signal.SIGINT, signal_received)
        run_sequence()
    else:
        request_control(args.action.upper(), args.coordinator_pid, args.coordinator_start_ticks,
                        args.request_utc, args.arm, args.arm_controller_pid)


if __name__ == '__main__':
    main()
