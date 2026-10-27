#!/usr/bin/env python3
"""Build YCSB from the qualified source; defer the TX build until its turn."""
import datetime,fcntl,hashlib,json,os,shlex,shutil,subprocess,time
from pathlib import Path
P=Path(__file__).resolve().parent;R=P.parent;W=Path('/home/ubuntu/axiom-pressure-service')
B=Path('/mnt/ebs-archive/axiom-durability-build');E=Path('/mnt/ebs-archive/axiom-durability-workload')
OUT=Path('/mnt/ebs-archive/axiom-pipeline-profile-v32-bin');OLD=R/'ycsb-v16'
state={'state':'PREPARING','steps':[]}
def digest(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def save():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
 (P/'benchmark-build.json').write_text(json.dumps(state,indent=2)+'\n')
def run(name,argv,cwd):
 state['current']=name;save();began=time.monotonic()
 with (P/(name+'.log')).open('w') as log:
  q=subprocess.run(list(map(str,argv)),cwd=cwd,stdout=log,stderr=subprocess.STDOUT)
 state['steps'].append({'name':name,'argv':list(map(str,argv)),'returncode':q.returncode,'seconds':time.monotonic()-began});save()
 assert q.returncode==0,name
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
 fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
 assert json.loads((P/'qualification-status.json').read_text())['state']=='PASS'
 assert not OUT.exists()
 OUT.mkdir()
 try:
  state['state']='BUILDING';save()
  # Preserve and hash the exact source used for both builds.
  prior=json.loads((R/'source-v29-manifest.json').read_text())
  names=sorted(set(prior['files']) | set(json.loads((P/'prepared-manifest.json').read_text())['files']) | {'include/batched_write_pacer.h','tests/test_batched_write_pacer.cpp','tests/test_compaction_versions.cpp','tests/test_rolling_sizing.cpp','tests/test_scan_fold_policy.cpp'})
  snap=R/'source-v32';snap.mkdir()
  hashes={}
  for name in names:
   source=W/name
   if not source.is_file():raise RuntimeError('missing source '+name)
   dest=snap/name;dest.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(source,dest);hashes[name]=digest(source)
  manifest={'created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'source':str(W),'snapshot':str(snap),'head':subprocess.check_output(['git','rev-parse','HEAD'],cwd=W,text=True).strip(),'files':hashes,'parent_manifest':str(R/'source-v29-manifest.json')}
  (R/'source-v32-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
  previous=json.loads((R/'benchmark-build-durability-final.json').read_text())
  for name,sha in previous['adapter_sources'].items():assert digest(W/name)==sha
  flags={}
  for line in (OLD/'CMakeFiles/ycsb.dir/flags.make').read_text().splitlines():
   if ' = ' in line:
    k,v=line.split(' = ',1);flags[k]=shlex.split(v.replace(str(R/'source-v16'),str(W)))
  objects={}
  for name in ('axiom_db','memory_ledger'):
   obj=OUT/(name+'.cc.o')
   run('build-'+name,['/usr/bin/c++',*flags['CXX_DEFINES'],*flags['CXX_INCLUDES'],*flags['CXX_FLAGS'],'-c',W/('third_party/YCSB-cpp/axiom/'+name+'.cc'),'-o',obj],W)
   objects['CMakeFiles/ycsb.dir/axiom/'+name+'.cc.o']=str(obj)
  link=[]
  for arg in shlex.split((OLD/'CMakeFiles/ycsb.dir/link.txt').read_text()):
   if arg.startswith('-Wl,--dependency-file='):continue
   if arg=='ycsb':arg=str(OUT/'ycsb')
   elif arg=='axiom-build/libaxiom_core.a':arg=str(B/'libaxiom_core.a')
   else:arg=objects.get(arg,arg)
   link.append(arg)
  run('link-ycsb',link,OLD)
  for name,sha in hashes.items():
   if name.startswith(('src/','include/','bench/workloads/','third_party/YCSB-cpp/')):assert digest(W/name)==sha,name
  state.update(state='PASS',binaries={str(OUT/n):digest(OUT/n) for n in ('ycsb',)},source_manifest=str(R/'source-v32-manifest.json'),qualification=str(P/'qualification-status.json'),cores={str(p):digest(p) for p in (B/'libaxiom_core.a',)},profile_notes='Preserved instrumented YCSB core and unchanged shared YCSB generator and measurement objects. TX build deferred until after A and E acceptance. No new benchmark settings.')
  save()
 except BaseException as error:
  state.update(state='FAILED',error=repr(error));save();raise
