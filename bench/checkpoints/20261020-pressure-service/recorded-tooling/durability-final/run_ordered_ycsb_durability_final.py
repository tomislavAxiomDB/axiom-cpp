#!/usr/bin/env python3
"""Prepared sequencer; requires an explicit recorded TX performance assessment."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import time

R = Path(__file__).resolve().parent
SERIES = R / 'ycsb-durability-final'
status = {'state': 'PREPARING', 'pid': os.getpid(), 'completed': []}

def save():
    status['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    temp = SERIES / 'series-status.json.tmp'
    temp.write_text(json.dumps(status, indent=2) + '\n')
    temp.replace(SERIES / 'series-status.json')

def run_step(name, script):
    status['current'] = name
    save()
    with (SERIES / (name + '.log')).open('w') as out:
        result = subprocess.run(['/usr/bin/python3', str(R / script)], stdout=out,
                                stderr=subprocess.STDOUT)
    assert result.returncode == 0, name + ' failed'

try:
    assert not (SERIES / 'series-status.json').exists(), 'series already exists'
    review = json.loads((SERIES / 'tx-review.json').read_text())
    assert review['proceed_with_ordered_ycsb'] is True, 'TX performance unresolved'
    assert json.loads((R / 'relational-durable-v22/run-status.json').read_text())['state'] == 'PASS'
    assert subprocess.check_output(['git','rev-parse','HEAD'],cwd='/home/ubuntu/axiom-pressure-service',text=True).strip() == review['commit_sha']
    save()
    assert json.loads((R/'benchmark-build-durability-final.json').read_text())['state'] == 'PASS'
    assert json.loads((R/'ycsb-namespace-checks-final/result.json').read_text())['state'] == 'PASS'
    order = json.loads((SERIES / 'plan.json').read_text())['order']
    assert order == ['e1b','a1b','a5b','b5b','c5b','d5b','e5b','f5b']
    for name in order:
        packet = SERIES / name
        unit = 'axiom-ycsb-eval-static-' + name + '-durability-final.service'
        status.update(state='RUNNING', current=name, unit=unit)
        save()
        command = ['systemd-run', '--user', '--unit=' + unit,
            '--property=WorkingDirectory=' + str(R), '--property=LimitNOFILE=1048576',
            '--property=MemoryMax=infinity', '--property=MemoryHigh=infinity',
            '--property=MemorySwapMax=infinity',
            '--property=StandardOutput=append:' + str(packet / 'controller.log'),
            '--property=StandardError=append:' + str(packet / 'controller.log'),
            '/usr/bin/python3', str(R / 'run_ycsb_durability_final.py'), name]
        subprocess.run(command, check=True)
        began = time.monotonic()
        while True:
            result_path = packet / 'run-status.json'
            result = json.loads(result_path.read_text()) if result_path.exists() else {}
            active = subprocess.check_output(['systemctl','--user','show',unit,
                '--property=ActiveState','--value'], text=True).strip()
            if result.get('state') == 'FAILED': raise RuntimeError(name + ': ' + str(result.get('error')))
            if active in ('inactive','failed'):
                assert result.get('state') == 'PASS', (name, active, result)
                break
            assert result_path.exists() or time.monotonic() - began < 60, 'controller did not initialize'
            time.sleep(2)
        assert result['permission_restore'] == 'PASS'
        assert json.loads((packet / 'summary.json').read_text())['state'] == 'PASS'
        assert json.loads((packet / 'archive.json').read_text())['state'] == 'VERIFIED'
        if name != 'f5b':
            assert json.loads((packet / 'deletion.json').read_text())['state'] == 'PASS'
        status['completed'].append(name)
        save()
    status['state'] = 'PASS'
    save()
except BaseException as error:
    status.update(state='FAILED', error=repr(error))
    save()
    raise
