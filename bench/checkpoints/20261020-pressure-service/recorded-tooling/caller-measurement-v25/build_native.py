#!/usr/bin/env python3
"""Build the unchanged native TX profile only after accepted A and E."""
import datetime,fcntl,hashlib,json,os,shutil,subprocess,sys,time
from pathlib import Path
P=Path(__file__).resolve().parent;R=P.parent;W=Path('/home/ubuntu/axiom-pressure-service')
E=Path('/mnt/ebs-archive/axiom-durability-workload');OUT=Path('/mnt/ebs-archive/axiom-caller-measurement-v25-bin')
sys.path.insert(0,str(R))
from validate_caller_measurement_v25_tx_plan import validate_tx_plan
state={'state':'BUILDING','steps':[]}
def digest(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();(P/'native-build.json').write_text(json.dumps(state,indent=2)+'\n')
def run(name,argv,cwd):
 state['current']=name;save();began=time.monotonic()
 with (P/(name+'.log')).open('w') as log:q=subprocess.run(list(map(str,argv)),cwd=cwd,stdout=log,stderr=subprocess.STDOUT)
 state['steps'].append({'name':name,'argv':list(map(str,argv)),'returncode':q.returncode,'seconds':time.monotonic()-began});save();assert q.returncode==0,name
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
 fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
 for name in ('a5b','e5b'):
  p=R/'ycsb-caller-measurement-v25'/name
  assert json.loads((p/'acceptance.json').read_text())['state']=='ACCEPTED'
  assert json.loads((p/'run-status.json').read_text())['state']=='PASS'
  assert json.loads((p/'deletion.json').read_text())['state']=='PASS'
 assert json.loads((P/'qualification-status.json').read_text())['state']=='PASS'
 assert not (OUT/'axiom-relational-mixed').exists()
 plan=validate_tx_plan();manifest=json.loads((R/'source-v25-manifest.json').read_text())
 for name,sha in manifest['files'].items():
  if name.startswith(('src/','include/','bench/workloads/')):assert digest(W/name)==sha,name
 flags=E/'engine/CMakeFiles/axiom_core.dir/flags.make';before=flags.read_bytes()
 assert b'-DAXIOM_INSTRUMENT=0' in before
 try:
  save()
  # No configuration changes. Recompile only affected native core objects.
  run('build-native',['cmake','--build',E,'-j4','--target','axiom-relational-mixed'],W)
  shutil.copy2(E/'axiom-relational-mixed',OUT/'axiom-relational-mixed')
  # One driver-level check for its distinct uninstrumented compilation profile.
  # Reuse the established small correctness settings; this is not a TX benchmark.
  checks=P/'native-driver-check';checks.mkdir()
  prior_checks=json.loads((R/'durability-driver-checks/results.json').read_text())
  argv=next(x['argv'] for x in prior_checks if x['name']=='axiom-sync').copy()
  argv[0]=str(OUT/'axiom-relational-mixed');argv[argv.index('--db')+1]=str(checks/'db')
  env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
  with (checks/'diagnostic.jsonl').open('w') as out,(checks/'stderr.log').open('w') as err:
   q=subprocess.run(argv,env=env,cwd=W,stdout=out,stderr=err)
  assert q.returncode==0,'native synchronous driver check failed'
  run('validate-native-driver',['python3',W/'bench/workloads/validate_relational_mixed.py',checks/'diagnostic.jsonl','--durable-transactions'],W)
  (checks/'result.json').write_text(json.dumps({'state':'PASS','argv':argv,'scope':'Small correctness settings; no representative TX measurement.'},indent=2)+'\n')
  assert flags.read_bytes()==before,'Native compile profile changed'
  for name,sha in manifest['files'].items():
   if name.startswith(('src/','include/','bench/workloads/')):assert digest(W/name)==sha,name
  plan['binary_sha256']=digest(OUT/'axiom-relational-mixed');plan['state']='PREPARED'
  (R/'relational-durable-v25/plan.json').write_text(json.dumps(plan,indent=2)+'\n')
  state.update(state='PASS',binary=str(OUT/'axiom-relational-mixed'),binary_sha256=plan['binary_sha256'],core_sha256=digest(E/'engine/libaxiom_core.a'),source_manifest=str(R/'source-v25-manifest.json'),qualification=str(P/'qualification-status.json'))
  save()
 except BaseException as error:
  state.update(state='FAILED',error=repr(error));save();raise
