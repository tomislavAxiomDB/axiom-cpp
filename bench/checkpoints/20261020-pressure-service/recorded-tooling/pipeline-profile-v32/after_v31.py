#!/usr/bin/env python3
import datetime,json,os,subprocess,time
from pathlib import Path
P=Path(__file__).resolve().parent; R=P.parent
S=R/'ycsb-profiling-v31/a5b'
state={'state':'WAITING_FOR_V31','pid':os.getpid(),'predecessor':str(S)}
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 f=P/'continuation-status.json';f.with_suffix('.tmp').write_text(json.dumps(state,indent=2)+'\n');f.with_suffix('.tmp').replace(f)
def run(label,path):
 state['state']=label;save()
 with (P/(label.lower()+'-controller.log')).open('w') as out:
  q=subprocess.run(['python3',str(path)],stdout=out,stderr=subprocess.STDOUT)
 if q.returncode:raise RuntimeError(label+' failed; inspect preserved logs')
try:
 save()
 while True:
  prior=json.loads((S/'run-status.json').read_text())
  assert prior['controller_pid']==2379891 and prior['started_utc']=='2026-10-23T02:51:31Z'
  if prior['state'] not in ('RUNNING','PASS'):raise RuntimeError('predecessor failed')
  if prior['state']=='PASS' and subprocess.check_output(['systemctl','--user','show',prior['unit'],'-p','MainPID','--value'],text=True).strip()=='0':break
  time.sleep(5)
 assert prior['permission_restore']=='PASS'
 assert json.loads((S/'deletion.json').read_text())['state']=='PASS'
 for name in ['native-identity.json','reopen-native-identity.json']:
  who=json.loads((S/name).read_text()); f=Path('/proc',str(who['native_pid']),'stat')
  assert not f.exists() or int(f.read_text().rsplit(')',1)[1].split()[19])!=who['native_start_ticks']
 run('QUALIFYING',P/'qualify.py')
 run('BUILDING',P/'build_benchmarks.py')
 state['state']='READY_FOR_BENCHMARK_REVIEW';save()
except BaseException as e:
 state.update(state='FAILED',error=repr(e));save();raise
