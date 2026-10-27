#!/usr/bin/env python3
"""Archive and retire the exact B load stopped for the user's configuration correction."""
import fcntl,json,os,re,stat,subprocess
from pathlib import Path
import run_ycsb_durability_waloff_final as runner
R=Path(__file__).resolve().parent
P=R/'ycsb-durability-waloff-final/b5b'
D='/dev/nvme2n1'
read=lambda p:json.loads(p.read_text())
lock=open('/mnt/nvme1/.axiom-benchmark.lock','a');fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
stop=read(P/'stop-receipt.json');result=read(P/'run-status.json');plan=read(P/'plan.json')
assert stop['state']=='STOPPED_INCOMPLETE' and stop['consumed'] is True and stop['stop_helper_returncode']==0
assert stop['request_utc']=='2026-10-22T05:17:58Z'
assert (stop['controller_pid'],stop['native_pid'],stop['native_start_ticks'])==(1439773,1439850,305662871)
assert stop['unit']=='axiom-ycsb-eval-static-b5b-durability-waloff-final.service'
assert stop['tracked_status']==str(P/'tracked-service.status')
assert result['state']=='FAILED' and result['controller_pid']==1439773 and result['started_utc']<stop['request_utc']
assert result['error']=="InterruptedError('tracked service received signal 15')" and result['permission_restore']=='PASS'
for pid in (1439773,1439850,1395479):assert not Path('/proc',str(pid)).exists()
for unit in (stop['unit'],'axiom-ycsb-durability-waloff-after-load-stop.service'):
 assert subprocess.check_output(['systemctl','--user','show',unit,'--property=MainPID','--value'],text=True).strip()=='0'
assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==runner.observe.SERIAL
s=os.stat(D);assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,6,0o660)
assert not (P/'summary.json').exists() and not (P/'archive.json').exists()
text=(P/'run.log').read_text()
assert not re.search(r'^(Load|Run) throughput',text,re.M)
progress=re.findall(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;',text,re.M)
peak=0
with (P/'resources.jsonl').open() as f:
 for l in f:
  row=json.loads(l);m=re.search(r'^VmHWM:\s*(\d+)',row['status'],re.M)
  if m:peak=max(peak,int(m.group(1)))
runner.save(P/'summary.json',{'state':'STOPPED_INCOMPLETE','phase':'load','reason':'User requires rolling-bottom ON for the September comparison, retaining pressure scheduling and 5% FPR.','stop':stop,'last_reported_utc':progress[-1][0],'last_reported_seconds':int(progress[-1][1]),'last_reported_operations':int(progress[-1][2]),'sampled_peak_rss_kib':peak,'native_exit_status':None,'reopen':'NOT_RUN'})
archive=runner.archive_packet(P,'kv-b5b-rolling-off-user-stopped-config-correction')
assert archive['state']=='VERIFIED' and runner.digest(archive['archive'])==archive['sha256']
namespace='axiom-ycsb-b5b-waloff.20261022';assert plan['namespace']==namespace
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
