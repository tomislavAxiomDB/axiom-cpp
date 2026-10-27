import datetime,hashlib,json,os,pathlib,shlex,subprocess
Q=pathlib.Path('/mnt/ebs-archive/axiom-page-checksums.20261027');P=Q/'compatibility-final';P.mkdir(exist_ok=True);S=pathlib.Path('/mnt/nvme1/axiom-page-checksums.20261027');W=pathlib.Path('/home/ubuntu/axiom-pressure-service')
(P/'bin').mkdir(exist_ok=True);(S/'compatibility-final').mkdir(exist_ok=True)
state={'state':'RUNNING','steps':[],'cases':[]};out=P/'compatibility.json'
def save(): out.write_text(json.dumps(state,indent=2)+'\n')
def run(name,cmd,cwd=None,expected=0):
 r=subprocess.run(list(map(str,cmd)),cwd=cwd,capture_output=True,text=True,env={**os.environ,'TMPDIR':str(S/'compatibility-final')})
 (P/(name+'.stdout')).write_text(r.stdout);(P/(name+'.stderr')).write_text(r.stderr)
 state['steps'].append({'name':name,'returncode':r.returncode,'argv':list(map(str,cmd))});save()
 assert r.returncode==expected,(name,r.returncode,r.stderr[-2000:]);return r
for basis in ['baseline','candidate']:
 B=pathlib.Path('/mnt/nvme1/axiom-durability-hardening.20261027/build-release') if basis=='baseline' else S/'build-release'
 state[basis+'_core_sha256']=hashlib.sha256((B/'libaxiom_core.a').read_bytes()).hexdigest()
 cc=json.loads((B/'compile_commands.json').read_text());cmd=shlex.split(next(x['command'] for x in cc if x['file'].endswith('/tests/test_ingest.cpp')))
 for target in (['compat-probe','corruption-regression'] if basis=='baseline' else ['compat-probe']):
  source=W/'tests'/('page_format_compat_probe.cpp' if target=='compat-probe' else 'test_database_page_corruption.cpp')
  obj=P/(basis+'-'+target+'.o');binary=P/'bin'/(basis+'-'+target)
  args=cmd[:];args[args.index('-o')+1]=str(obj);args[-1]=str(source)
  if basis=='baseline': args=[x.replace(str(W),str(Q/'baseline-source')) if x.startswith('-I') else x for x in args]
  run(basis+'-'+target+'-compile',args,cwd=B)
  link=shlex.split((B/'CMakeFiles/test_ingest.dir/link.txt').read_text());link=[x for x in link if not x.startswith('-Wl,--dependency-file=')]
  link=[str(obj) if x.endswith('tests/test_ingest.cpp.o') else x for x in link];link[link.index('-o')+1]=str(binary)
  run(basis+'-'+target+'-link',link,cwd=B)
  state[basis+'-'+target+'_sha256']=hashlib.sha256(binary.read_bytes()).hexdigest();save()
r=run('baseline-corruption-regression',[P/'bin/baseline-corruption-regression'],expected=1)
assert 'Get did not reject damage' in r.stderr,r.stderr[-2000:]
old=P/'bin/baseline-compat-probe';new=P/'bin/candidate-compat-probe'
for kind in ['raw','public']:
 for pool in [False,True]:
  case=kind+('-pool' if pool else '-directory');path=S/'compatibility-final'/case;backing=str(path)+'.pool' if pool else '-'
  args=[kind,path,backing]
  run(case+'-create',[old,'create',*args]);run(case+'-old-verify',[old,'verify',*args])
  before=json.loads(run(case+'-before',[old,'inventory',*args]).stdout)
  run(case+'-new-verify',[new,'verify',*args]);after=json.loads(run(case+'-after-open',[new,'inventory',*args]).stdout)
  assert {k:v for k,v in before.items() if k.endswith('.sst')}=={k:v for k,v in after.items() if k.endswith('.sst')},'Opening rewrote SSTs'
  run(case+'-upgrade',[new,'upgrade',*args]);run(case+'-verify-upgraded',[new,'verify-upgraded',*args])
  before_refusal=json.loads(run(case+'-before-refusal',[new,'inventory',*args]).stdout)
  refusal=run(case+'-old-refusal',[old,'verify-upgraded',*args],expected=1)
  assert 'REFUSED' in refusal.stderr
  after_refusal=json.loads(run(case+'-after-refusal',[new,'inventory',*args]).stdout)
  assert before_refusal==after_refusal,'Old reader modified database while refusing new format'
  state['cases'].append({'case':case,'state':'PASS','old_binary_refuses':True,'refusal_preserves_all_files':True,'open_preserves_existing_ssts':True});save()
state['state']='PASS';save();print(json.dumps({'state':state['state'],'cases':state['cases']}))
