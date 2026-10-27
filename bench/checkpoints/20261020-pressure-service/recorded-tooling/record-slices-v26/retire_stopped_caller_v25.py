#!/usr/bin/env python3
import fcntl,json,os,stat,subprocess
from pathlib import Path
import run_ycsb_caller_measurement_v25 as runner
R=Path(__file__).resolve().parent;P=R/'ycsb-caller-measurement-v25/a5b';D='/dev/nvme2n1'
read=lambda p:json.loads(p.read_text())
lock=open('/mnt/nvme1/.axiom-benchmark.lock','a');fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
stop=read(R/'caller-v25-a-stop-receipt.json');result=read(P/'run-status.json');plan=read(P/'plan.json')
request=read(R/'caller-v25-a-stop-request.json')
assert request['requested_utc']=='2026-10-22T18:44:57Z'
assert stop['state']=='STOPPED_BY_USER' and stop['both_processes_absent']
assert (stop['controller_pid'],stop['native_pid'])==(2009329,2009384)
assert result['state']=='FAILED' and result['controller_pid']==2009329
assert result['started_utc']<request['requested_utc']
assert result['error']=="InterruptedError('tracked service received signal 15')"
for pid in (2009329,2009384):assert not Path('/proc',str(pid)).exists()
assert subprocess.check_output(['systemctl','--user','show',stop['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==runner.observe.SERIAL
s=os.stat(D);assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,6,0o660)
archive=read(P/'archive.json');assert archive['state']=='VERIFIED' and runner.digest(archive['archive'])==archive['sha256']
namespace='axiom-ycsb-a5b-caller-v25.20261022';assert plan['namespace']==namespace
logical_root=next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
expected=read(P/'catalog-before.json');assert len(expected['nodes'])==5905
env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
env.update(plan['environment']);env.update(TZ='UTC',LC_ALL='C',TMPDIR='/mnt/nvme1')
cleanup={'state':'RUNNING','started_utc':runner.observe.utc(),'namespace':namespace,'archive':archive}
try:
 subprocess.run(['sudo','-n','chown',str(os.getuid()),D],check=True)
 subprocess.run(['sudo','-n','chmod','600',D],check=True)
 before=json.loads(json.dumps(runner.idle_catalog()))
 assert all(before['nodes'].get(k)==v for k,v in expected['nodes'].items())
 selected={k:v for k,v in before['nodes'].items() if k==namespace or k.startswith(namespace+'/')}
 assert selected and before['nodes'][namespace]['directory']
 assert {k:v for k,v in before['nodes'].items() if k not in selected}==expected['nodes']
 manifest={'confirm_namespace':namespace,'backing':D,'logical_root':logical_root,'capacity_bytes':runner.observe.CAPACITY,'entries':[{'name':k,'directory':v['directory'],'bytes':v['size']} for k,v in selected.items()]}
 runner.save(P/'delete-manifest.json',manifest)
 helper='/mnt/ebs-archive/axiom-durability-ycsb-final/namespace-delete'
 assert runner.digest(helper)==read(R/'benchmark-build-durability-final.json')['binaries'][helper]
 with (P/'delete.log').open('w') as log:
  q=subprocess.run([helper,'raw',D,logical_root,namespace,str(P/'delete-manifest.json')],env=env,stdout=log,stderr=subprocess.STDOUT)
 assert q.returncode==0
 after=json.loads(json.dumps(runner.idle_catalog()))
 assert after['nodes']==expected['nodes'] and after['allocated_bytes']==expected['allocated_bytes']
 cleanup.update(state='PASS',removed_entries=len(selected),retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'],other_files_unchanged=True)
 runner.save(P/'deletion.json',cleanup)
except BaseException as e:
 cleanup.update(state='FAILED',error=repr(e));raise
finally:
 rc=subprocess.run(['sudo','-n','chown','0:6',D]).returncode
 rc|=subprocess.run(['sudo','-n','chmod','660',D]).returncode
 s=os.stat(D);cleanup['permission_restore']='PASS' if rc==0 and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,6,0o660) else 'FAILED'
 cleanup['finished_utc']=runner.observe.utc();runner.save(P/'cleanup-final.json',cleanup)
print(json.dumps(cleanup),flush=True)
