#!/usr/bin/env python3
"""Finish the priority control before qualifying and launching geometric A."""
import datetime
import json
import os
from pathlib import Path
import subprocess
import time

R=Path(__file__).resolve().parent
P=R/'geometric-size-v24'
CONTROL=R/'september-control/a5b'
UNIT='axiom-ycsb-eval-static-a5b-september-control.service'
state=dict(state='WAITING_FOR_SEPTEMBER',pid=os.getpid(),started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),steps=[])
read=lambda p:json.loads(p.read_text())
def save():
    state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
    tmp=P/'sequence-status.json.tmp';tmp.write_text(json.dumps(state,indent=2)+'\n');tmp.replace(P/'sequence-status.json')
def run(name,path):
    state.update(state='RUNNING',current=name);save()
    began=time.monotonic()
    with (P/(name+'-controller.log')).open('w') as log:
        result=subprocess.run(['python3',str(path)],cwd=R,stdout=log,stderr=subprocess.STDOUT)
    state['steps'].append(dict(name=name,returncode=result.returncode,seconds=time.monotonic()-began));save()
    assert result.returncode==0, name+' failed; original log preserved'
try:
    assert not (P/'sequence-status.json').exists()
    save()
    while True:
        control=read(CONTROL/'run-status.json')
        assert (control['unit'],control['controller_pid'],control['started_utc'])==(UNIT,1849259,'2026-10-22T15:52:11Z')
        assert control['state']!='FAILED',control
        pid=subprocess.check_output(['systemctl','--user','show',UNIT,'--property=MainPID','--value'],text=True).strip()
        if control['state']=='PASS' and pid=='0':break
        assert pid=='1849259','control exited without a completed result'
        time.sleep(2)
    run('september-io-comparison',R/'report_device_io_comparison.py')
    run('retire-september-child',R/'finish_september_control.py')
    run('qualification',P/'qualify.py')
    run('benchmark-build',P/'build_benchmarks.py')
    from validate_geometric_size_v24_plan import validate_predecessor,validate_plan
    validate_predecessor()
    for name in ('a5b','e5b'):validate_plan(name)
    packet=R/'ycsb-geometric-size-v24/a5b'
    unit='axiom-ycsb-eval-static-a5b-geometric-size-v24.service'
    assert not (packet/'tracked-service.status').exists()
    subprocess.run(['systemd-run','--user','--unit='+unit,'--property=WorkingDirectory='+str(R),
        '--property=LimitNOFILE=1048576','--property=MemoryMax=infinity','--property=MemoryHigh=infinity',
        '--property=MemorySwapMax=infinity','--property=StandardOutput=append:'+str(packet/'controller.log'),
        '--property=StandardError=append:'+str(packet/'controller.log'),
        '/usr/bin/python3',str(R/'run_ycsb_geometric_size_v24.py'),'a5b'],check=True)
    state.update(state='A_LAUNCHED',current='a5b',unit=unit,packet=str(packet),
                 next='Monitor A through completion and review its performance and I/O. E requires explicit recorded acceptance of A; synchronous TX follows E.')
    save()
except BaseException as error:
    state.update(state='FAILED',error=repr(error));save();raise
