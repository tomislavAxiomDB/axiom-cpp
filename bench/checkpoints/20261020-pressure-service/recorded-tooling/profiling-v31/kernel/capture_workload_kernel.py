#!/usr/bin/python3
import datetime,json,pathlib,re,subprocess,time
R=pathlib.Path('/mnt/nvme1/axiom-pressure-service.20261020/profiling-v31');S=R.parent/'ycsb-profiling-v31/a5b';deadline=time.monotonic()+3600
PID=2379937;TICKS='313429711';BINARY='/mnt/ebs-archive/axiom-partition-result-alignment-v29-bin/ycsb'
def save(**x):(R/'workload-kernel-watcher-status.json').write_text(json.dumps(dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),**x),indent=2)+'\n')
def guard():
 p=pathlib.Path('/proc')/str(PID);f=(p/'stat').read_text().rsplit(')',1)[1].split();assert f[19]==TICKS and f[0] not in ('X','Z');assert str((p/'exe').resolve())==BINARY
 recorded=json.loads((S/'native-identity.json').read_text());assert recorded['native_pid']==PID and str(recorded['native_start_ticks'])==TICKS
 assert json.loads((S/'run-status.json').read_text())['state']=='RUNNING'
assert not (R/'workload-a-kernel').exists()
save(state='WAITING_FOR_CPU_WORKLOAD_CAPTURE',pid=PID,start_ticks=TICKS,trigger=str(R/'workload-status.json'))
try:
 while time.monotonic()<deadline:
  guard();p=R/'workload-status.json'
  if p.exists():
   cpu=json.loads(p.read_text());assert cpu['state']=='CAPTURED',cpu
   with (S/'run.log').open('rb') as f:f.seek(max(0,(S/'run.log').stat().st_size-300000));tail=f.read().decode(errors='replace')
   progress=[l for l in tail.splitlines() if re.match(r'\d{4}-\d\d-\d\d .* sec: \d+ operations;',l) and '[READ:' in l]
   assert progress and int(re.search(r'sec: (\d+) operations;',progress[-1])[1])>=100000000
   save(state='CAPTURING',pid=PID,start_ticks=TICKS,cpu_capture=cpu,progress=progress[-1])
   with (R/'workload-a-kernel.stdout').open('w') as out,(R/'workload-a-kernel.stderr').open('w') as err:
    result=subprocess.run(['sudo','-n','/usr/bin/python3',str(R/'capture_kernel.py'),'--pid',str(PID),'--start-ticks',TICKS,'--seconds','8','--label','workload-a-kernel','--mode','both','--stack-every','16'],stdout=out,stderr=err)
   assert result.returncode==0,result.returncode
   subprocess.run(['/usr/bin/python3',str(R/'summarize_kernel.py'),str(R/'workload-a-kernel')],check=True)
   save(state='COMPLETE',pid=PID,start_ticks=TICKS,returncode=result.returncode,progress_at_trigger=progress[-1]);break
  time.sleep(2)
 else:raise TimeoutError('workload CPU capture did not complete')
except BaseException as e:save(state='FAILED',error=repr(e),pid=PID,start_ticks=TICKS);raise
