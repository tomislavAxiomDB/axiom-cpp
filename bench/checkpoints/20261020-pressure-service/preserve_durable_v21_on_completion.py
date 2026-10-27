#!/usr/bin/env python3
"""Preserve the completed candidate; this observer cannot stop or launch a run."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import time

R = Path(__file__).resolve().parent
P = R / 'relational-durable-v21'
OUT = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
UNIT = 'axiom-ycsb-eval-relational-durable-v21.service'
STATUS = R / 'durable-v21-preservation-status.json'

def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as source:
        while data := source.read(4 << 20): h.update(data)
    return h.hexdigest()

def save(path, value):
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(value, indent=2) + '\n'); tmp.replace(path)

state = {'state': 'WAITING', 'pid': os.getpid(), 'tracked_unit': UNIT}
try:
    while not (P / 'run-status.json').exists():
        launch = json.loads((R/'barrier-coalesce-v21/candidate-launch-status.json').read_text())
        assert launch['state'] != 'FAILED', 'candidate qualification/launch failed'
        time.sleep(10)
    while True:
        result = json.loads((P / 'run-status.json').read_text())
        service = subprocess.check_output(['systemctl','--user','show',UNIT,
            '-p','ActiveState','-p','MainPID','-p','ExecMainStatus'],text=True)
        if result['state'] != 'RUNNING' and 'MainPID=0' in service: break
        state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        save(STATUS,state); time.sleep(15)
    assert result['state'] == 'PASS' and result['returncode'] == 0 and result['permission_restore'] == 'PASS', result
    assert 'ActiveState=inactive' in service and 'ExecMainStatus=0' in service, service
    with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX)
        native = Path('/proc') / str(result['native_pid'])
        assert not native.exists() or int((native/'stat').read_text().rsplit(')',1)[1].split()[19]) != result['native_start_ticks']
        manifest = json.loads((R/'source-v21-manifest.json').read_text())
        for name, sha in manifest['files'].items(): assert digest(Path(manifest['snapshot'])/name) == sha, name
        plan = json.loads((P/'plan.json').read_text()); assert digest(plan['argv'][0]) == plan['binary_sha256']
        summary = json.loads((P/'summary.json').read_text()); assert summary['state'] == 'PASS'
        shutil.copy2(R/'source-v21-manifest.json',P/'source-manifest.json')
        shutil.copy2(R/'validation-durability-v21.json',P/'qualification.json')
        archive = OUT/'relational-durable-v21-completed.tar.gz'
        assert not archive.exists() and shutil.disk_usage(OUT).free > (300 << 20)
        with tarfile.open(archive,'w:gz',compresslevel=1) as tar: tar.add(P,arcname=P.name)
        files = 0
        with tarfile.open(archive,'r:gz') as tar:
            for member in tar:
                if not member.isfile(): continue
                h = hashlib.sha256()
                with tar.extractfile(member) as source:
                    while data := source.read(4 << 20): h.update(data)
                assert h.hexdigest() == digest(P/Path(member.name).relative_to(P.name)),member.name
                files += 1
        receipt = {'state':'VERIFIED','archive':str(archive),'sha256':digest(archive),
                   'bytes':archive.stat().st_size,'files':files,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat()}
        save(P/'archive.json',receipt);save(R/'relational-durable-v21-archive.json',receipt)
        shutil.copy2(P/'summary.json',OUT/'relational-durable-v21-summary.json')
        review = {'state':'READY_FOR_PERFORMANCE_REVIEW','committed_s':summary['committed_s'],
                  'peak_rss_kib':summary['peak_rss_kib'],'throughput_change_percent':summary['throughput_change_percent'],
                  'correctness':'PASS','archive':receipt,'comparison_caveat':summary['comparison_caveat'],
                  'next':'Assess full TX performance, then requested 1B A,E and 5B A-F. No next run is launched by this observer.'}
        save(R/'durable-v21-finished-review.json',review)
        state.update(state='PRESERVED_REVIEW_REQUIRED',archive=receipt)
except BaseException as error:
    state.update(state='FAILED',error=repr(error));raise
finally:
    state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();save(STATUS,state)
