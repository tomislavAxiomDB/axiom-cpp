import datetime,fcntl,hashlib,json,os,shlex,shutil,stat,subprocess,sys
from pathlib import Path

out=Path('/mnt/ebs-archive/axiom-relational-wal-catalog-overlap.20261030')
source=out/'source'
scratch=Path('/mnt/nvme1/axiom-relational-wal-catalog-overlap.20261030')
old=Path('/mnt/ebs-archive/axiom-relational-layer.20261027')
def read(p):return json.loads(Path(p).read_text())
def save(p,value):Path(p).write_text(json.dumps(value,indent=2)+'\n')
def digest(p):
 h=hashlib.sha256()
 with Path(p).open('rb') as f:
  for block in iter(lambda:f.read(1<<20),b''):h.update(block)
 return h.hexdigest()

with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
 fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
 gate_paths=[out/'qualification-status.json', out/'qualification-orders-status.json']
 for path in gate_paths:
  gate=read(path);assert gate['state']=='PASS',(str(path),gate)
  assert all(step.get('returncode')==0 for step in gate.get('steps',[])),path
 manifest=read(out/'source-manifest.json')
 for name,expected in manifest.items():assert digest(source/name)==expected,name

 assert read(Path('/mnt/ebs-archive/axiom-relational-shared-load-v2.20261029/mixed-diagnostic/run-status.json'))['state']=='PASS'
 # Match the sealed original driver and every shared native compilation unit.
 # Paths/build locations and output object names differ; code-generation
 # options and definitions must match, including the driver's ordinary -O3.
 def flags(entry):
  return [arg for arg in shlex.split(entry['command']) if arg.startswith(('-D','-O','-f','-m','-g','-std'))]
 reference=read(old/'build-provenance-performance/compile_commands.json')
 candidate=read(scratch/'build-performance/compile_commands.json')
 ref={Path(e['file']).name:flags(e) for e in reference if '/src/' in e['file'] or e['file'].endswith('/order_comparison.cpp')}
 checked={}
 for entry in candidate:
  name=Path(entry['file']).name
  if name in ref:
   assert flags(entry)==ref[name],(name,flags(entry),ref[name])
   checked[name]=flags(entry)
 assert all(name in checked for name in ref),set(ref)-set(checked)
 save(out/'compiler-profile-check.json',{'returncode':0,'matched_units':len(checked),'flags':checked})

 profiles=out/'profiles';profiles.mkdir(exist_ok=True)
 for name in ('relational_mixed_profile.json','snapshot_production_profile.json'):
  shutil.copy2(old/'profiles'/name,profiles/name)
  assert digest(old/'profiles'/name)==digest(profiles/name)
 binaries=out/'bin';binaries.mkdir(exist_ok=True)
 shutil.copy2(scratch/'build-performance/order_comparison',binaries/'order_comparison')
 provenance=out/'build-provenance-performance';provenance.mkdir(exist_ok=True)
 for name in ('CMakeCache.txt','compile_commands.json','CMakeFiles/order_comparison.dir/flags.make','CMakeFiles/order_comparison.dir/link.txt','engine/CMakeFiles/axiom_core.dir/flags.make','engine/CMakeFiles/axiom_relational.dir/flags.make'):
  dest=provenance/name;dest.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(scratch/'build-performance'/name,dest)
 packet=scratch/'representative-axiom-r1';packet.mkdir(exist_ok=False)
 assert (out/'representative-axiom-r1').resolve()==packet.resolve()
 plan=read(Path('/mnt/ebs-archive/axiom-relational-tx-storage.20261030/representative-axiom-r1/plan-executable.json'))
 original=dict(plan)
 plan.update(packet=str(packet),scratch=str(scratch/'representative-axiom-r1'),
  unit='axiom-ycsb-eval-relational-wal-catalog-overlap-r1-20261030.service',binary=str(binaries/'order_comparison'),
  axiom_path=str(Path(plan['axiom_path']).parent/'axiom-relational-wal-catalog-overlap.20261030'),
  mixed_profile=str(profiles/'relational_mixed_profile.json'),engine_profile=str(profiles/'snapshot_production_profile.json'),
  postgres_schema=str(source/'bench/relational/postgres_order.sql'),retained_catalog=str(profiles/'catalog-before.json'),
  seal=str(out/'seal.json'),qualification=[str(out/'qualification-gates.json'),str(out/'compiler-profile-check.json')])
 allowed={'packet','scratch','unit','binary','axiom_path','mixed_profile','engine_profile','postgres_schema','retained_catalog','seal','qualification'}
 assert all(plan[k]==v for k,v in original.items() if k not in allowed)
 save(out/'profile-diff.json',{'returncode':0,'only_changed_fields':{k:{'before':original[k],'after':plan[k]} for k in allowed if original[k]!=plan[k]}})
 device=plan['raw_device'];info=os.stat(device)
 assert (info.st_uid,info.st_gid,stat.S_IMODE(info.st_mode))==(0,6,0o660)
 assert not list(Path('/sys/class/block',Path(device).name,'holders').iterdir())
 assert subprocess.call(['sudo','-n','fuser',device],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)==1
 # Privileged O_RDONLY catalog inspection; no permission changes or Mount.
 program='import json,sys;sys.path.insert(0,sys.argv[1]);from run_representative import catalog;print(json.dumps(catalog(json.load(sys.stdin))))'
 result=subprocess.run(['sudo','-n','/usr/bin/python3','-c',program,str(source/'bench/relational')],input=json.dumps(plan),text=True,capture_output=True,check=True)
 catalog=json.loads(result.stdout)
 assert catalog['nodes']==read('/mnt/ebs-archive/axiom-relational-tx-underfeed.20261030/catalog-after.json')['nodes']
 save(profiles/'catalog-before.json',catalog)
 free=plan['raw_capacity_bytes']-catalog['info']['data_start_bytes']-catalog['allocated_bytes']
 assert free>=plan['minimum_scratch_free_bytes'],('raw headroom',free,plan['minimum_scratch_free_bytes'])
 namespace=Path(plan['axiom_path']).name
 assert not any(name==namespace or name.startswith(namespace+'/') for name in catalog['nodes'])
 save(out/'qualification-gates.json',{'returncode':0,'receipts':{str(p):digest(p) for p in gate_paths}})
 save(packet/'plan-executable.json',plan)
 paths=[source/name for name in manifest]+[binaries/'order_comparison',packet/'plan-executable.json',out/'qualification-gates.json',out/'compiler-profile-check.json',out/'profile-diff.json']
 paths+=list(profiles.iterdir())+gate_paths+[Path(plan['catalog_reader'])]
 save(out/'seal.json',{'state':'SEALED','utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'files':{str(p):digest(p) for p in paths}})
 save(out/'representative-prepared.json',{'state':'PASS','plan':str(packet/'plan-executable.json'),'unit':plan['unit'],'raw_free_bytes':free,'retained_nodes':len(catalog['nodes']),'compiled_units_checked':len(checked)})
 print(json.dumps(read(out/'representative-prepared.json')))
