#!/usr/bin/env python3
"""Preserve a completed TX check and retire only its own child namespace."""
import fcntl,json,os,shutil,stat,subprocess
from pathlib import Path
import run_ycsb_caller_measurement_v25 as runner
R=Path(__file__).resolve().parent;P=R/'relational-durable-v25';D='/dev/nvme2n1'
read=lambda p:json.loads(p.read_text())
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
 fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
 result=read(P/'run-status.json');plan=read(P/'plan.json')
 assert result['state']=='PASS' and result['returncode']==0 and result['permission_restore']=='PASS'
 assert result['unit']=='axiom-ycsb-eval-relational-durable-v25.service'
 assert subprocess.check_output(['systemctl','--user','show',result['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
 proc=Path('/proc')/str(result['native_pid'])
 assert not proc.exists() or int((proc/'stat').read_text().rsplit(')',1)[1].split()[19])!=result['native_start_ticks']
 assert runner.digest(plan['argv'][0])==plan['binary_sha256']
 assert read(P/'summary.json')['state']=='PASS'
 assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
 original=os.stat(D);assert (original.st_uid,original.st_gid,stat.S_IMODE(original.st_mode))==(0,6,0o660)
 for source,name in [(R/'source-v25-manifest.json','source-manifest.json'),(R/'caller-measurement-v25/qualification-status.json','qualification.json'),(R/'caller-measurement-v25/native-build.json','native-build.json')]:shutil.copy2(source,P/name)
 if not (P/'archive.json').exists():runner.archive_packet(P,'relational-durable-v25-completed')
 archive=read(P/'archive.json');assert archive['state']=='VERIFIED' and runner.digest(archive['archive'])==archive['sha256']
 db=Path(plan['argv'][plan['argv'].index('--db')+1]);namespace=db.name
 assert namespace=='axiom-durable-tx-v25.20261022'
 expected=read(P/'catalog-before.json');assert len(expected['nodes'])==5905 and expected['allocated_bytes']==184707710976
 env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')};env.update(plan['environment'])
 cleanup={'state':'RUNNING','namespace':namespace,'started_utc':runner.observe.utc(),'archive':archive}
 try:
  subprocess.run(['sudo','-n','chown',str(os.getuid()),D],check=True)
  subprocess.run(['sudo','-n','chmod','600',D],check=True)
  before=json.loads(json.dumps(runner.idle_catalog()))
  other={k:v for k,v in before['nodes'].items() if k!=namespace and not k.startswith(namespace+'/')}
  assert other==expected['nodes']
  runner.delete_child(namespace,str(db.parent),P,env)
  after=json.loads(json.dumps(runner.idle_catalog()))
  assert after['nodes']==expected['nodes'] and after['allocated_bytes']==expected['allocated_bytes']
  cleanup.update(state='PASS',retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'],other_files_unchanged=True)
 except BaseException as error:
  cleanup.update(state='FAILED',error=repr(error));raise
 finally:
  rc=subprocess.run(['sudo','-n','chown',f'{original.st_uid}:{original.st_gid}',D]).returncode
  rc|=subprocess.run(['sudo','-n','chmod','660',D]).returncode
  now=os.stat(D);cleanup['permission_restore']='PASS' if rc==0 and (now.st_uid,now.st_gid,stat.S_IMODE(now.st_mode))==(0,6,0o660) else 'FAILED'
  if cleanup['permission_restore']!='PASS':cleanup['state']='FAILED'
  cleanup['finished_utc']=runner.observe.utc();runner.save(P/'cleanup-final.json',cleanup)
 assert cleanup['state']=='PASS'
 shutil.copy2(P/'summary.json',runner.PRESERVE/'relational-durable-v25-summary.json')
 print(json.dumps(cleanup,indent=2))
