#!/usr/bin/env python3
"""Run 5B A-F with rolling bottom, pressure scheduling and 5% FPR after exact configuration validation."""
import datetime,json,os,subprocess,time
from pathlib import Path
from validate_size_distance_v23_full_plan import validate_predecessor, validate_plan
R=Path(__file__).resolve().parent
S=R/'ycsb-size-distance-v23-full5b';OLD=R/'relational-durable-v23'
status={'state':'CHECKING_STOPPED_PREDECESSOR','pid':os.getpid(),'completed':[],'current':None,'predecessor':str(OLD)}
def save():
 status['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 tmp=S/'series-status.json.tmp';tmp.write_text(json.dumps(status,indent=2)+'\n');tmp.replace(S/'series-status.json')
def read(p):return json.loads(p.read_text())
def active(unit):return subprocess.check_output(['systemctl','--user','show',unit,'--property=ActiveState','--value'],text=True).strip()
try:
 assert not (S/'series-status.json').exists()
 review=read(OLD/'acceptance.json');assert review['state']=='ACCEPTED'
 assert subprocess.check_output(['git','rev-parse','HEAD'],cwd='/home/ubuntu/axiom-pressure-service',text=True).strip()==read(R/'source-v23-manifest.json')['head']
 assert read(R/'size-distance-v23/benchmark-build.json')['state']=='PASS'
 assert read(R/'ycsb-namespace-checks-final/result.json')['state']=='PASS'
 order=read(S/'plan.json')['order'];assert order==['a5b','b5b','c5b','d5b','e5b','f5b']
 save()
 validate_predecessor()
 for name in order:validate_plan(name)
 status['predecessor_state']='A_E_TX_ACCEPTED_AND_CHILDREN_RETIRED';save()
 for name in order:
  packet=S/name;unit='axiom-ycsb-eval-static-'+name+'-size-distance-v23-full5b.service'
  status.update(state='RUNNING',current=name,unit=unit);save()
  subprocess.run(['systemd-run','--user','--unit='+unit,'--property=WorkingDirectory='+str(R),'--property=LimitNOFILE=1048576','--property=MemoryMax=infinity','--property=MemoryHigh=infinity','--property=MemorySwapMax=infinity','--property=StandardOutput=append:'+str(packet/'controller.log'),'--property=StandardError=append:'+str(packet/'controller.log'),'/usr/bin/python3',str(R/'run_ycsb_size_distance_v23_full.py'),name],check=True)
  began=time.monotonic()
  while True:
   path=packet/'run-status.json';result=read(path) if path.exists() else {}
   if result.get('state')=='FAILED':raise RuntimeError(name+': '+str(result.get('error')))
   if active(unit) in ('inactive','failed'):
    assert result.get('state')=='PASS',(name,result);break
   assert path.exists() or time.monotonic()-began<60,'controller did not initialize'
   time.sleep(2)
  assert result['permission_restore']=='PASS'
  assert read(packet/'summary.json')['state']=='PASS'
  assert read(packet/'archive.json')['state']=='VERIFIED'
  if name!='f5b':assert read(packet/'deletion.json')['state']=='PASS'
  status['completed'].append(name);save()
 status['state']='PASS';save()
except BaseException as e:
 status.update(state='FAILED',error=repr(e));save();raise
