#!/usr/bin/env python3
"""Run WAL-off 5B A-F after the user-stopped WAL-on load is archived and retired."""
import datetime,json,os,subprocess,time
from pathlib import Path
from run_ycsb_durability_waloff_final import validate_stopped_wal_on_load
R=Path(__file__).resolve().parent
S=R/'ycsb-durability-waloff-final';OLD=R/'ycsb-durability-final'
status={'state':'CHECKING_STOPPED_PREDECESSOR','pid':os.getpid(),'completed':[],'current':None,'predecessor':str(OLD/'a5b')}
def save():
 status['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 tmp=S/'series-status.json.tmp';tmp.write_text(json.dumps(status,indent=2)+'\n');tmp.replace(S/'series-status.json')
def read(p):return json.loads(p.read_text())
def active(unit):return subprocess.check_output(['systemctl','--user','show',unit,'--property=ActiveState','--value'],text=True).strip()
try:
 assert not (S/'series-status.json').exists()
 review=read(S/'tx-review.json');assert review['proceed_with_ordered_ycsb'] is True
 assert subprocess.check_output(['git','rev-parse','HEAD'],cwd='/home/ubuntu/axiom-pressure-service',text=True).strip()==review['commit_sha']
 assert read(R/'benchmark-build-durability-final.json')['state']=='PASS'
 assert read(R/'ycsb-namespace-checks-final/result.json')['state']=='PASS'
 order=read(S/'plan.json')['order'];assert order==['a5b','b5b','c5b','d5b','e5b','f5b']
 save()
 validate_stopped_wal_on_load()
 status['wal_on_predecessor']='STOPPED_AFTER_COMPLETED_LOAD_ARCHIVED_AND_RETIRED';save()
 for name in order:
  packet=S/name;unit='axiom-ycsb-eval-static-'+name+'-durability-waloff-final.service'
  status.update(state='RUNNING',current=name,unit=unit);save()
  subprocess.run(['systemd-run','--user','--unit='+unit,'--property=WorkingDirectory='+str(R),'--property=LimitNOFILE=1048576','--property=MemoryMax=infinity','--property=MemoryHigh=infinity','--property=MemorySwapMax=infinity','--property=StandardOutput=append:'+str(packet/'controller.log'),'--property=StandardError=append:'+str(packet/'controller.log'),'/usr/bin/python3',str(R/'run_ycsb_durability_waloff_final.py'),name],check=True)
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
