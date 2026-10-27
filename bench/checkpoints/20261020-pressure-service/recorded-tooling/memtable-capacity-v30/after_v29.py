#!/usr/bin/env python3
"""Finish the immutable same-binary control, then run the authorized capacity trial."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import time

P=Path(__file__).resolve().parent
R=P.parent
S=R/'ycsb-memtable-capacity-v30'
OLD=R/'ycsb-partition-result-alignment-v29/a5b'
sys.path.insert(0,str(R))
from validate_memtable_capacity_v30_plan import validate_plan, validate_predecessor

state={'state':'WAITING_V29_COMPLETION','pid':os.getpid(),'steps':[]}
def save():
    state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
    dest=P/'continuation-status.json';tmp=dest.with_suffix('.tmp')
    tmp.write_text(json.dumps(state,indent=2)+'\n');tmp.replace(dest)
def run(name,argv):
    state.update(state='PREPARING',current=name);save();start=time.monotonic()
    with (P/(name+'-controller.log')).open('w') as out:
        q=subprocess.run(list(map(str,argv)),stdout=out,stderr=subprocess.STDOUT)
    state['steps'].append(dict(name=name,returncode=q.returncode,seconds=time.monotonic()-start));save()
    if q.returncode:raise RuntimeError(name+' failed; inspect retained log')

try:
    save();validate_plan('a5b')
    while True:
        previous=json.loads((OLD/'run-status.json').read_text())
        assert previous['controller_pid']==2295520
        assert previous['started_utc']=='2026-10-22T21:46:42Z'
        if previous['state']=='FAILED':raise RuntimeError('v29 correctness/lifecycle failure; diagnose before replacement')
        if previous['state']=='PASS' and subprocess.check_output(['systemctl','--user','show',
            previous['unit'],'-p','MainPID','--value'],text=True).strip()=='0':break
        time.sleep(5)
    validate_predecessor()
    run('native-capacity-verification',['/usr/bin/python3',P/'verify_capacity.py'])
    unit='axiom-ycsb-eval-static-a5b-memtable-capacity-v30.service'
    packet=S/'a5b'
    assert not (packet/'tracked-service.status').exists()
    run('launch-a',['systemd-run','--user','--unit='+unit,
        '--property=WorkingDirectory='+str(packet),
        '--property=StandardOutput=append:'+str(packet/'controller.log'),
        '--property=StandardError=append:'+str(packet/'controller.log'),
        '/usr/bin/python3',R/'run_ycsb_memtable_capacity_v30.py','a5b'])
    deadline=time.monotonic()+90
    while not (packet/'native-identity.json').exists():
        if (packet/'run-status.json').exists():
            assert json.loads((packet/'run-status.json').read_text())['state']=='RUNNING'
        if time.monotonic()>deadline:raise TimeoutError('native launch identity missing')
        time.sleep(1)
    identity=json.loads((packet/'native-identity.json').read_text())
    active=json.loads((packet/'run-status.json').read_text())
    assert active['state']=='RUNNING'
    (S/'series-status.json').write_text(json.dumps(dict(state='RUNNING',current='a5b',completed=[],
        active=active,native=identity),indent=2)+'\n')
    state.update(state='A5B_RUNNING',active=active,native=identity,
        next='Complete the capacity experiment and compare with same-binary v29 and September. Parent load/A/E/TX recovery remains unfinished.')
    save()
except BaseException as error:
    state.update(state='FAILED',error=repr(error));save();raise
