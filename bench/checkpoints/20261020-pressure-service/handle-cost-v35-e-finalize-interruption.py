"""Archive and retire only the exact user-stopped v35 E run; never stop any process."""
import fcntl, inspect, json, os, stat, subprocess, sys
from pathlib import Path
sys.dont_write_bytecode = True
P=Path(__file__).resolve().parent
R=P.parent.parent
A=P/'e5b'
sys.path.insert(0,str(R));sys.path.insert(0,str(R/'pipeline-profile-v32/full5b'))
import run_ycsb_pipeline_profile_v32 as lifecycle
from catalog_guard import make_idle_catalog
lifecycle.idle_catalog=make_idle_catalog(lifecycle.observe.catalog)
read=lambda p:json.loads(Path(p).read_text())
D='/dev/nvme2n1'
unit='axiom-ycsb-eval-static-e5b-handle-cost-v35.service'
namespace='axiom-ycsb-e5b-handle-cost-v35.20261023'
lock=open('/mnt/nvme1/.axiom-benchmark.lock','a');fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
stop=read(A/'stop-request.json');status=read(A/'run-status.json');plan=read(A/'plan.json')
assert lifecycle.digest(R/'run_ycsb_pipeline_profile_v32.py')=='3f7b1fdd550cff96a85f96802ee5dd137fc72df9e2003c892cb56908428d9020'
assert lifecycle.digest(R/'pipeline-profile-v32/full5b/catalog_guard.py')=='75eb80860662d8c9ff6a263baff912a44ec46af06a8089c1f35d2011dcbe17d6'
assert lifecycle.digest('/mnt/ebs-archive/axiom-durability-ycsb-final/namespace-delete')==read(R/'benchmark-build-durability-final.json')['binaries']['/mnt/ebs-archive/axiom-durability-ycsb-final/namespace-delete']
assert stop['request_utc']=='2026-10-23T19:27:58Z' and stop['unit']==unit
assert (stop['controller_pid'],stop['controller_start_ticks'],stop['native_pid'],stop['native_start_ticks'])==(2790087,319370563,2790136,319371054)
assert status['state']=='FAILED' and status['error']=="InterruptedError('tracked service received signal 15')"
assert status['controller_pid']==2790087 and status['started_utc']<stop['request_utc']
assert status['permission_restore']=='PASS'
assert read(A/'native-identity.json')=={'native_pid':2790136,'native_start_ticks':319371054}
assert plan['namespace']==namespace
for pid in (2790087,2790136):assert not Path('/proc',str(pid)).exists()
props=dict(l.split('=',1) for l in subprocess.check_output(['systemctl','--user','show',unit,'--property=ActiveState,MainPID,InvocationID'],text=True).strip().splitlines())
assert props['ActiveState'] in ('inactive','failed') and props['MainPID']=='0'
assert props['InvocationID']=='9e876e56a8294356afd05e24abe23445'
assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==lifecycle.observe.SERIAL
assert not (A/'archive.json').exists() and not (A/'summary.json').exists()
stop.update(state='STOPPED_INCOMPLETE',stop_helper_returncode=0,consumed=True,native_gone=True,controller_gone=True)
lifecycle.save(A/'stop-receipt.json',stop);lifecycle.save(P/'stop-receipt.json',stop)
before=read(A/'catalog-before.json');assert len(before['nodes'])==5905 and before['allocated_bytes']==184707710976
initial=os.stat(D);assert (initial.st_uid,initial.st_gid,stat.S_IMODE(initial.st_mode))==(0,6,0o660)
result={'state':'RUNNING','unit':unit,'started_utc':lifecycle.observe.utc(),'namespace':namespace,'controller_pid':2790087,'controller_start_ticks':319370563,'native_pid':2790136,'native_start_ticks':319371054,'original_failed_status_preserved':True,'stop_scope':'This exact E run only; no future candidate','derived_from':'/mnt/nvme1/axiom-pressure-service.20261020/pipeline-budget-2x-v33/finalize_interruption.py','derived_source_sha256':'1b63ed35cf1678b3524704ad1a325fc30c78b742a589baea7c6eb512aeceabc2'}
try:
 subprocess.run(['sudo','-n','chown',str(os.getuid()),D],check=True)
 subprocess.run(['sudo','-n','chmod','600',D],check=True)
 stopped=json.loads(json.dumps(lifecycle.idle_catalog()))
 assert all(stopped['nodes'].get(k)==v for k,v in before['nodes'].items())
 assert {k:v for k,v in stopped['nodes'].items() if k!=namespace and not k.startswith(namespace+'/')}==before['nodes']
 lifecycle.save(A/'catalog-stopped.json',stopped)
 lifecycle.save(A/'summary.json',{'state':'STOPPED_INCOMPLETE','reason':stop['instruction'],'stop':stop,'native_exit_status':None,'load':'INCOMPLETE','workload':'NOT_STARTED','reopen':'NOT_RUN','performance_claim':None,'retained_files_unchanged':True})
 archive=lifecycle.archive_packet(A,'kv-e5b-handle-cost-v35-user-stopped-incomplete')
 # Retain all qualified deletion checks; this one exact user-stopped namespace
 # requires STOPPED_INCOMPLETE rather than falsely marking its benchmark PASS.
 source=inspect.getsource(lifecycle.delete_child)
 old="assert summary['state'] == 'PASS'"
 assert source.count(old)==1
 replacement="assert summary['state'] == 'STOPPED_INCOMPLETE'\n    assert namespace == 'axiom-ycsb-e5b-handle-cost-v35.20261023'\n    assert packet == R / 'handle-cost-v35/followups/e5b'\n    assert summary['stop']['consumed'] is True and summary['stop']['stop_helper_returncode'] == 0"
 context=dict(lifecycle.__dict__);exec(compile(source.replace(old,replacement),'qualified-delete-user-interrupted-v35-E','exec'),context)
 env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
 env.update(plan['environment']);env.update(TZ='UTC',LC_ALL='C',TMPDIR='/mnt/nvme1')
 logical_root=next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
 context['delete_child'](namespace,logical_root,A,env)
 after=json.loads(json.dumps(lifecycle.idle_catalog()))
 assert after['nodes']==before['nodes'] and after['allocated_bytes']==before['allocated_bytes']
 result.update(state='PASS',native_gone=True,controller_gone=True,archive=archive,deletion=read(A/'deletion.json'),retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'],benchmark_state='STOPPED_INCOMPLETE')
except BaseException as error:
 result.update(state='FAILED',error=repr(error));raise
finally:
 rc=subprocess.run(['sudo','-n','chown','0:6',D]).returncode
 rc|=subprocess.run(['sudo','-n','chmod','660',D]).returncode
 st=os.stat(D)
 result['permission_restore']='PASS' if rc==0 and (st.st_uid,st.st_gid,stat.S_IMODE(st.st_mode))==(0,6,0o660) else 'FAILED'
 if result['permission_restore']!='PASS':result['state']='FAILED'
 result['original_controller_permission_restore']=status['permission_restore']
 result['finished_utc']=lifecycle.observe.utc()
 lifecycle.save(A/'cancellation-final.json',result)
 lifecycle.save(P/'e-cancellation-final.json',result)
print(json.dumps(result),flush=True)
