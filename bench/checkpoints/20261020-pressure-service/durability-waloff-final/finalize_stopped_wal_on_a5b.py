#!/usr/bin/env python3
"""Preserve the completed load and retire only the exact user-stopped A5B child."""
import fcntl, json, os, re, stat, subprocess
from pathlib import Path
import run_ycsb_durability_waloff_final as runner

R=Path(__file__).resolve().parent
P=R/'ycsb-durability-final/a5b'
D='/dev/nvme2n1'
read=lambda p:json.loads(p.read_text())
lock=open('/mnt/nvme1/.axiom-benchmark.lock','a')
fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
stopped=read(P/'stop-receipt.json')
assert stopped['state']=='STOPPED_AFTER_LOAD' and stopped['consumed'] is True
assert stopped['request_utc']=='2026-10-22T04:31:50Z' and stopped['stop_helper_returncode']==0
assert (stopped['controller_pid'],stopped['native_pid'],stopped['native_start_ticks'])==(1357460,1357510,305211673)
assert stopped['unit']=='axiom-ycsb-eval-static-a5b-durability-final.service'
assert stopped['tracked_status']==str(P/'tracked-service.status')
result=read(P/'run-status.json')
assert result['controller_pid']==1357460 and result['started_utc']<stopped['request_utc']
assert result['state']=='FAILED' and result['error']=="InterruptedError('tracked service received signal 15')"
for pid in (1357460,1357510,1382994):assert not Path('/proc',str(pid)).exists()
for unit in (stopped['unit'],'axiom-ycsb-durability-waloff-final-sequence.service'):
 assert subprocess.check_output(['systemctl','--user','show',unit,'--property=MainPID','--value'],text=True).strip()=='0'
assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==runner.observe.SERIAL
assert not (P/'summary.json').exists() and not (P/'archive.json').exists()
s=os.stat(D)
assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(1000,6,0o660)

# The service group stop interrupted its chown. Preserve that failure and
# record a separate verified restoration; never overwrite the original status.
catalog=json.loads(json.dumps(runner.idle_catalog()))
before=read(P/'catalog-before.json')
assert len(before['nodes'])==5905
assert all(catalog['nodes'].get(k)==v for k,v in before['nodes'].items())
runner.save(P/'catalog-stopped.json',catalog)
subprocess.run(['sudo','-n','chown','0:6',D],check=True)
subprocess.run(['sudo','-n','chmod','660',D],check=True)
s=os.stat(D)
assert (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,6,0o660)
runner.save(P/'permission-restore-after-stop.json',{'state':'PASS','utc':runner.observe.utc(),
 'original_controller_permission_restore':result['permission_restore'],
 'before':{'uid':1000,'gid':6,'mode':'0o660'},'after':{'uid':0,'gid':6,'mode':'0o660'}})

text=(P/'run.log').read_text()
def metric(name):
 values=re.findall(r'^'+re.escape(name)+r': ([0-9.e+]+)$',text,re.M)
 assert len(values)==1,(name,values)
 return float(values[0])
assert metric('Load operations(ops)')==5000000000
assert not re.search(r'^Run throughput',text,re.M)
progress=re.findall(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;',text,re.M)
peak=0
with (P/'resources.jsonl').open() as source:
 for line in source:
  row=json.loads(line);m=re.search(r'^VmHWM:\s*(\d+)',row['status'],re.M)
  if m:peak=max(peak,int(m.group(1)))
summary={'state':'STOPPED_INCOMPLETE','reason':stopped['user_direction'],'stop':stopped,
 'load':{'state':'COMPLETED_REPORTED','operations':5000000000,'runtime_seconds':metric('Load runtime(sec)'),
         'throughput_ops_s':metric('Load throughput(ops/sec)'),'wal':'on','acknowledgement':'asynchronous'},
 'workload':{'state':'STOPPED_INCOMPLETE','last_reported_utc':progress[-1][0],
             'last_reported_seconds':int(progress[-1][1]),'last_reported_operations':int(progress[-1][2])},
 'sampled_peak_rss_kib':peak,'rss_scope':'Whole observed process through stop; sampled, not wait4 or load-only.',
 'native_exit_status':None,'reopen':'NOT_RUN','retained_files_unchanged':True,
 'correctness_scope':'Load completion was reported. No completed workload or final reopen validation is claimed.'}
runner.save(P/'summary.json',summary)
receipt=runner.archive_packet(P,'kv-a5b-wal-on-load-workload-user-stopped')
print(json.dumps({'load':summary['load'],'archive':receipt}),flush=True)

plan=read(P/'plan.json')
assert plan['namespace']=='axiom-ycsb-a5b-durable.20261022'
logical_root=next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
env.update(plan['environment']);env.update(TZ='UTC',LC_ALL='C',TMPDIR='/mnt/nvme1')
cleanup={'state':'RUNNING','started_utc':runner.observe.utc(),'namespace':plan['namespace']}
try:
 subprocess.run(['sudo','-n','chown',str(os.getuid()),D],check=True)
 subprocess.run(['sudo','-n','chmod','600',D],check=True)
 runner.delete_child(plan['namespace'],logical_root,P,env)
 after=json.loads(json.dumps(runner.idle_catalog()))
 assert after['nodes']==before['nodes'], 'original retained root differs'
 assert after['allocated_bytes']==before['allocated_bytes']
 cleanup.update(state='PASS',retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'])
except BaseException as error:
 cleanup.update(state='FAILED',error=repr(error));raise
finally:
 rc=subprocess.run(['sudo','-n','chown','0:6',D]).returncode
 rc|=subprocess.run(['sudo','-n','chmod','660',D]).returncode
 s=os.stat(D)
 cleanup['permission_restore']='PASS' if rc==0 and (s.st_uid,s.st_gid,stat.S_IMODE(s.st_mode))==(0,6,0o660) else 'FAILED'
 cleanup['finished_utc']=runner.observe.utc()
 runner.save(P/'cleanup-final.json',cleanup)
print(json.dumps(cleanup),flush=True)
