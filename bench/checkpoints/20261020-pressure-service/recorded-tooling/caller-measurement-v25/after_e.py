#!/usr/bin/env python3
"""Wait for the exact inherited E controller, qualify v25, and launch A only."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import time

P = Path(__file__).resolve().parent
R = P.parent
S = R/'ycsb-caller-measurement-v25'
state = {'state':'WAITING_FOR_E', 'pid':os.getpid(), 'steps':[]}

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    tmp = P/'continuation-status.tmp'
    tmp.write_text(json.dumps(state,indent=2)+'\n')
    tmp.replace(P/'continuation-status.json')

def step(name, argv):
    state.update(state='RUNNING', current=name);save()
    start=time.monotonic()
    q=subprocess.run(argv)
    state['steps'].append({'name':name,'argv':argv,'returncode':q.returncode,
                           'seconds':time.monotonic()-start});save()
    if q.returncode:raise RuntimeError(name+' failed')

try:
    save()
    while True:
        predecessor=json.loads((R/'ycsb-geometric-size-v24/e5b/run-status.json').read_text())
        assert predecessor['controller_pid']==1957702
        assert predecessor['unit']=='axiom-ycsb-eval-static-e5b-geometric-size-v24.service'
        if predecessor['state']=='FAILED':raise RuntimeError('predecessor E failed')
        if predecessor['state']=='PASS':
            pid=subprocess.check_output(['systemctl','--user','show',predecessor['unit'],
                                         '--property=MainPID','--value'],text=True).strip()
            if pid=='0':break
        time.sleep(5)
    step('assess-v24-e',['python3',str(R/'assess_geometric_v24_kv.py'),'e5b'])
    step('qualify',['python3',str(P/'qualify.py')])
    step('build-ycsb',['python3',str(P/'build_benchmarks.py')])
    step('validate-plans',['python3',str(R/'validate_caller_measurement_v25_plan.py')])
    unit='axiom-ycsb-eval-static-a5b-caller-measurement-v25.service'
    step('launch-a',['systemd-run','--user','--unit='+unit,'--property=Type=exec',
                     '--property=WorkingDirectory='+str(R),
                     'python3',str(R/'run_ycsb_caller_measurement_v25.py'),'a5b'])
    (S/'series-status.json').write_text(json.dumps({'state':'RUNNING','current':'a5b',
        'completed':[],'order':['a5b','e5b'],'unit':unit},indent=2)+'\n')
    state.update(state='A_LAUNCHED',current='a5b',unit=unit);save()
except BaseException as error:
    state.update(state='FAILED',error=repr(error));save();raise
