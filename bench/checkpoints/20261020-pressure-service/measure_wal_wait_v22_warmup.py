#!/usr/bin/env python3
"""One bounded timing capture during candidate warmup, never its measured phase."""
from pathlib import Path
import datetime,json,os,subprocess,time
r=Path(__file__).resolve().parent;p=r/'relational-durable-v22';q=r/'barrier-tail-v22'
state={'state':'WAITING_FOR_CANDIDATE','pid':os.getpid(),'question':'After eliminating repeated short-tail submissions, how does WaitForWal compare with v21 1492us and pool Sync383us? Full-throughput and submission counts determine whether the cost was reduced.','action':'A reduced wait supports the dependency fix; if still long, attribute the remaining enqueue/completion/wakeup interval before selecting another change. Full throughput decides performance acceptance.','limitation':'Uprobes perturb timing. Short warmup intervals can differ in compaction work; these times are not uninstrumented latency or end-to-end speedup.'}
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 t=q/'warmup-profile-status.json.tmp';t.write_text(json.dumps(state,indent=2)+'\n');t.replace(q/'warmup-profile-status.json')
def identity(pid):return int(Path('/proc',str(pid),'stat').read_text().rsplit(')',1)[1].split()[19])
def last_samples(path):
 with path.open('rb') as f:
  f.seek(0,2);f.seek(max(0,f.tell()-100000));data=f.read().splitlines()
 result=[]
 for line in data:
  try:row=json.loads(line)
  except ValueError:continue
  if row.get('event')=='mixed-sample':result.append(row)
 return result
save()
try:
 while not (p/'run-status.json').exists():
  launch=json.loads((q/'candidate-launch-status.json').read_text())
  if launch['state']=='FAILED':raise RuntimeError('candidate qualification/launch failed; no profile executed')
  time.sleep(10)
 run=json.loads((p/'run-status.json').read_text());assert run['state']=='RUNNING',run
 pid=run['native_pid'];ticks=run['native_start_ticks'];assert identity(pid)==ticks
 begin=None
 while begin is None:
  if (p/'diagnostic.jsonl').exists():
   for line in (p/'diagnostic.jsonl').open():
    try:row=json.loads(line)
    except ValueError:continue
    if row.get('event')=='mixed-begin':begin=row;break
  assert identity(pid)==ticks
  if begin is None:time.sleep(10)
 target=begin['begin_monotonic_ns']+240*10**9
 while time.monotonic_ns()<target:
  assert identity(pid)==ticks;time.sleep(max(0,min(10,(target-time.monotonic_ns())/1e9)))
 assert time.monotonic_ns()<begin['warmup_end_monotonic_ns']-60*10**9,'warmup profile window has passed'
 assert identity(pid)==ticks
 plan=json.loads((p/'plan.json').read_text());binary=plan['argv'][0]
 assert Path('/proc',str(pid),'exe').resolve()==Path(binary)
 template=(r/'relational-durable-v19/commit-wait-warmup.bt').read_text()
 program=template.replace(str(r/'durability-v19-bin/axiom-relational-mixed'),binary).replace('1132230',str(pid))
 symbols=subprocess.check_output(['nm',binary],text=True)
 for symbol in ['_ZN5axiom8Database10WaitForWalEm','_ZN5axiom7storage12_GLOBAL__N_16Volume4SyncEb']:
  assert symbol in symbols,'required timing symbol missing: '+symbol
 (p/'commit-wait-warmup.bt').write_text(program)
 state.update(state='CAPTURING',native_pid=pid,native_start_ticks=ticks,phase='warmup',probe_seconds=8,begin_monotonic_ns=time.monotonic_ns(),before_samples=last_samples(p/'diagnostic.jsonl'))
 save()
 with (p/'commit-wait-warmup.log').open('w') as log:
  result=subprocess.run(['sudo','-n','bpftrace',str(p/'commit-wait-warmup.bt')],stdout=log,stderr=subprocess.STDOUT,timeout=30)
 state.update(end_monotonic_ns=time.monotonic_ns(),returncode=result.returncode,after_samples=last_samples(p/'diagnostic.jsonl'))
 assert result.returncode==0,'timing capture failed'
 assert state['end_monotonic_ns']<begin['warmup_end_monotonic_ns'],'capture crossed into scored section'
 text=(p/'commit-wait-warmup.log').read_text()
 assert '@wait_us[' in text and '@pool_us[axiom-walsync]' in text,'timing capture did not cover required paths'
 assert 'Lost ' not in text and 'lost events' not in text,'timing capture reported losses'
 state['state']='CAPTURED_REVIEW_REQUIRED'
 (p/'commit-wait-warmup.json').write_text(json.dumps(state,indent=2)+'\n')
except BaseException as error:
 state.update(state='FAILED',error=repr(error));raise
finally:save()
