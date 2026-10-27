#!/usr/bin/env python3
"""Validate completed native output without inventing the lost child exit status."""
from pathlib import Path
import datetime,fcntl,hashlib,json,os,shutil,subprocess,tarfile
import run_rocks_durable_tx as run
r=Path(__file__).resolve().parent;p=r/'rocks-durable-tx';out=Path('/home/ubuntu/axiom-pressure-service-results.20261020')
def write(name,value):
 f=p/name;t=f.with_suffix(f.suffix+'.tmp');t.write_text(json.dumps(value,indent=2)+'\n');t.replace(f)
def sha(f):return hashlib.sha256(Path(f).read_bytes()).hexdigest()
state={'state':'FINALIZING','pid':os.getpid(),'started_utc':datetime.datetime.now(datetime.timezone.utc).isoformat()}
write('completion-assessment.json',state)
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
 fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
 try:
  original=json.loads((p/'run-status.json').read_text())
  assert original['state']=='FAILED' and original['native_pid']==1235304 and original['native_start_ticks']==303928588
  assert original['error']=="PermissionError(13, 'Permission denied')"
  assert not Path('/proc/1235304').exists()
  unit=subprocess.check_output(['systemctl','--user','show',original['unit'],'-p','MainPID','-p','ActiveState'],text=True)
  assert 'MainPID=0' in unit and 'ActiveState=failed' in unit
  assert "'/proc/1235304/io'" in (p/'controller.log').read_text()
  plan=json.loads((p/'plan.json').read_text())
  for name,digest in plan['files'].items():assert sha(p/name)==digest,name
  rows=[json.loads(x) for x in (p/'diagnostic.jsonl').read_text().splitlines()]
  assert rows[-1]['event']=='complete' and rows[-1]['status']=='PASS'
  assert not any(x.get('event')=='failure' for x in rows)
  valid=subprocess.run(['python3',str(p/'validate_relational_mixed.py'),str(p/'diagnostic.jsonl'),'--durable-transactions'],capture_output=True,text=True)
  (p/'validation.log').write_text(valid.stdout+valid.stderr);assert valid.returncode==0
  env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')};env.update(plan['environment'])
  run.calibration('after',plan,env)
  m=next(x for x in rows if x.get('event')=='phase' and x.get('phase')=='mixed-measurement');complete=rows[-1]
  summary={'state':'VALIDATED_NATIVE_OUTPUT_EXIT_STATUS_UNKNOWN','measurement':m,'complete':complete,'committed_s':m['committed_s'],'peak_rss_kib':complete['peak_rss_kib'],'transaction_sync':True,'wal':'on','comparison_contract':plan['comparison_contract'],'native_completion_event':'PASS','model_reopen_validator':'PASS','calibration_before_after':'PASS','native_exit_status':None,'controller_failure':original,'limitation':'The controller lost its child exit status when /proc/PID/io became unreadable during exit. Native output includes completed measurement, both model validations, final close and PASS with full RSS. Do not relabel this as a clean controller/native-exit PASS.'}
  write('summary.json',summary)
  assessment={'state':'VALIDATED_NATIVE_OUTPUT_EXIT_STATUS_UNKNOWN','validator':'PASS','calibration':'PASS','native_completion_event':'PASS','native_exit_status':None,'original_controller_state':'FAILED','native_pid':1235304,'native_start_ticks':303928588,'committed_s':m['committed_s'],'peak_rss_kib':complete['peak_rss_kib'],'allows_independent_axiom_work':True,'scope':'The original observer failure remains. All native workload/check phases finished; independent Axiom qualification may proceed after process/device idle. No claim of a recovered native exit status.'}
  write('completion-assessment.json',assessment)
  archive=out/'rocks-durable-tx-completed-with-observer-gap.tar.gz';assert not archive.exists()
  files=[f for f in p.iterdir() if f.is_file() and f.name!='device-calibration.bin'];hashes={f.name:sha(f) for f in files}
  with tarfile.open(archive,'w:gz',compresslevel=1) as tar:
   for f in files:tar.add(f,arcname=p.name+'/'+f.name)
  with tarfile.open(archive,'r:gz') as tar:
   for member in tar:
    if member.isfile():assert hashlib.sha256(tar.extractfile(member).read()).hexdigest()==hashes[Path(member.name).name]
  receipt={'state':'VERIFIED','run_state':summary['state'],'archive':str(archive),'sha256':sha(archive),'files':hashes,'bytes':archive.stat().st_size,'excluded_disposable_data':['rocksdb/db','device-calibration.bin']}
  write('archive.json',receipt);(r/'rocks-durable-tx-archive.json').write_text(json.dumps(receipt,indent=2)+'\n');shutil.copy2(p/'summary.json',out/'rocks-durable-tx-summary.json')
 except BaseException as error:
  state.update(state='FAILED',error=repr(error));write('completion-finalizer-status.json',state);raise
 state.update(state='COMPLETE_WITH_RECORDED_OBSERVER_GAP',archive=str(archive),finished_utc=datetime.datetime.now(datetime.timezone.utc).isoformat());write('completion-finalizer-status.json',state)
