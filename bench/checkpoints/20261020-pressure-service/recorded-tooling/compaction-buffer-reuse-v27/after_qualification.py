#!/usr/bin/env python3
"""Preserve the stopped predecessor, then launch only the qualified A arm."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import time

P = Path(__file__).resolve().parent
R = P.parent
S = R / 'ycsb-compaction-buffer-reuse-v27'
state = {'state': 'WAITING_QUALIFICATION', 'pid': os.getpid(), 'steps': []}

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (P / 'continuation-status.json').write_text(json.dumps(state, indent=2) + '\n')

def run(name, argv):
    state.update(state='PREPARING', current=name)
    save()
    started = time.monotonic()
    with (P / (name + '-controller.log')).open('w') as log:
        q = subprocess.run(list(map(str, argv)), stdout=log, stderr=subprocess.STDOUT)
    state['steps'].append({'name': name, 'returncode': q.returncode,
        'seconds': time.monotonic() - started})
    save()
    if q.returncode:
        raise RuntimeError(name + ' failed; see retained log')

try:
    save()
    while True:
        q = json.loads((P / 'qualification-status.json').read_text())
        assert q['pid'] == 2136969, 'qualification identity changed'
        if q['state'] == 'FAILED':
            raise RuntimeError('qualification failed; no representative launch')
        if q['state'] == 'PASS':
            unit = 'axiom-compaction-buffer-reuse-v27-qualification.service'
            if subprocess.check_output(['systemctl', '--user', 'show', unit,
                '-p', 'MainPID', '--value'], text=True).strip() == '0':
                break
        time.sleep(2)
    run('retire-stopped-v26', ['/usr/bin/python3', R / 'retire_stopped_slices_v26.py'])
    run('validate-plans', ['/usr/bin/python3', R / 'validate_compaction_buffer_reuse_v27_plan.py'])
    run('build-benchmark', ['/usr/bin/python3', P / 'build_benchmarks.py'])
    unit = 'axiom-ycsb-eval-static-a5b-compaction-buffer-reuse-v27.service'
    packet = S / 'a5b'
    assert not (packet / 'tracked-service.status').exists()
    run('launch-a', ['systemd-run', '--user', '--unit=' + unit,
        '--property=WorkingDirectory=' + str(packet),
        '--property=StandardOutput=append:' + str(packet / 'controller.log'),
        '--property=StandardError=append:' + str(packet / 'controller.log'),
        '/usr/bin/python3', R / 'run_ycsb_compaction_buffer_reuse_v27.py', 'a5b'])
    deadline = time.monotonic() + 90
    while not (packet / 'native-identity.json').exists():
        if (packet / 'run-status.json').exists():
            result = json.loads((packet / 'run-status.json').read_text())
            assert result['state'] == 'RUNNING', result
        if time.monotonic() > deadline:
            raise TimeoutError('native launch identity missing')
        time.sleep(1)
    identity = json.loads((packet / 'native-identity.json').read_text())
    result = json.loads((packet / 'run-status.json').read_text())
    assert result['state'] == 'RUNNING'
    state.update(state='A5B_RUNNING', active=result, native=identity,
        next='Measure original-profile5Bload recovery first. No E/TX automatically launched.')
    (S / 'series-status.json').write_text(json.dumps({'state': 'RUNNING',
        'current': 'a5b', 'completed': [], 'active': result,
        'native': identity}, indent=2) + '\n')
    save()
    run('launch-profile', ['systemd-run', '--user',
        '--unit=axiom-compaction-buffer-reuse-v27-load-profile',
        '--property=StandardOutput=append:' + str(P / 'profile-controller.log'),
        '--property=StandardError=append:' + str(P / 'profile-controller.log'),
        '/usr/bin/python3', P / 'profile_load.py'])
    state.update(state='A5B_RUNNING')
    save()
except BaseException as error:
    state.update(state='FAILED', error=repr(error))
    save()
    raise
