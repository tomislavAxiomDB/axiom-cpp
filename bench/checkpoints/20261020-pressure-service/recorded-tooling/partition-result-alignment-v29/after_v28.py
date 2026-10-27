#!/usr/bin/env python3
"""Finish immutable v28, then qualify and measure the evidenced layout repair."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import time

P = Path(__file__).resolve().parent
R = P.parent
OLD = R / 'ycsb-independent-pacing-v28/a5b'
S = R / 'ycsb-partition-result-alignment-v29'
sys.path.insert(0, str(R))
from validate_partition_result_alignment_v29_plan import validate_plan, validate_predecessor

state = {'state': 'WAITING_V28_COMPLETION', 'pid': os.getpid(), 'steps': []}

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    dest = P / 'continuation-status.json'
    dest.with_suffix('.tmp').write_text(json.dumps(state, indent=2) + '\n')
    dest.with_suffix('.tmp').replace(dest)

def run(name, argv):
    state.update(state='PREPARING', current=name)
    save()
    started = time.monotonic()
    with (P / (name + '-controller.log')).open('w') as log:
        result = subprocess.run(list(map(str, argv)), stdout=log, stderr=subprocess.STDOUT)
    state['steps'].append({'name': name, 'returncode': result.returncode,
                           'seconds': time.monotonic() - started})
    save()
    if result.returncode:
        raise RuntimeError(name + ' failed; inspect retained log')

try:
    save()
    for arm in ['a5b', 'e5b']:
        validate_plan(arm)
    while True:
        previous = json.loads((OLD / 'run-status.json').read_text())
        assert previous['controller_pid'] == 2229682
        assert previous['started_utc'] == '2026-10-22T21:01:49Z'
        if previous['state'] == 'FAILED':
            raise RuntimeError('v28 correctness/lifecycle failure; diagnose before replacement')
        if previous['state'] == 'PASS':
            if subprocess.check_output(['systemctl', '--user', 'show', previous['unit'],
                '-p', 'MainPID', '--value'], text=True).strip() == '0':
                break
        time.sleep(5)
    validate_predecessor()
    run('qualify', ['/usr/bin/python3', P / 'qualify.py'])
    run('build-benchmark', ['/usr/bin/python3', P / 'build_benchmarks.py'])
    unit = 'axiom-ycsb-eval-static-a5b-partition-result-alignment-v29.service'
    packet = S / 'a5b'
    assert not (packet / 'tracked-service.status').exists()
    run('launch-a', ['systemd-run', '--user', '--unit=' + unit,
        '--property=WorkingDirectory=' + str(packet),
        '--property=StandardOutput=append:' + str(packet / 'controller.log'),
        '--property=StandardError=append:' + str(packet / 'controller.log'),
        '/usr/bin/python3', R / 'run_ycsb_partition_result_alignment_v29.py', 'a5b'])
    deadline = time.monotonic() + 90
    while not (packet / 'native-identity.json').exists():
        if (packet / 'run-status.json').exists():
            assert json.loads((packet / 'run-status.json').read_text())['state'] == 'RUNNING'
        if time.monotonic() > deadline:
            raise TimeoutError('native launch identity missing')
        time.sleep(1)
    identity = json.loads((packet / 'native-identity.json').read_text())
    active = json.loads((packet / 'run-status.json').read_text())
    assert active['state'] == 'RUNNING'
    (S / 'series-status.json').write_text(json.dumps({'state': 'RUNNING',
        'current': 'a5b', 'completed': [], 'active': active, 'native': identity}, indent=2) + '\n')
    state.update(state='A5B_RUNNING', active=active, native=identity,
        next='Measure load/A recovery; E and original synchronous TX follow healthy load/A.')
    save()
    run('launch-profile', ['systemd-run', '--user',
        '--unit=axiom-partition-result-alignment-v29-load-profile',
        '--property=StandardOutput=append:' + str(P / 'profile-controller.log'),
        '--property=StandardError=append:' + str(P / 'profile-controller.log'),
        '/usr/bin/python3', P / 'profile_load.py'])
    state.update(state='A5B_RUNNING')
    save()
except BaseException as error:
    state.update(state='FAILED', error=repr(error))
    save()
    raise
