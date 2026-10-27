#!/usr/bin/env python3
"""Qualify exact-child removal, then reclaim only the archived completed v18 DB."""
from pathlib import Path
import datetime,fcntl,hashlib,importlib.util,json,os,re,shlex,stat,subprocess,time
import run_relational_durable_v21 as observe
R=Path(__file__).resolve().parent
Q=R/'barrier-tail-v22'
OUT=R/'namespace-retirement-v22'
B=Path('/mnt/ebs-archive/axiom-durability-build')
DEVICE=observe.DEVICE
state={'state':'WAITING_FOR_QUALIFICATION','pid':os.getpid()}
OUT.mkdir(exist_ok=True)
def sha(path):
 h=hashlib.sha256()
 with Path(path).open('rb') as f:
  while data:=f.read(4<<20):h.update(data)
 return h.hexdigest()
def save(path,obj):
 tmp=path.with_suffix(path.suffix+'.tmp');tmp.write_text(json.dumps(obj,indent=2)+'\n');tmp.replace(path)
def status():
 state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat();save(OUT/'status.json',state)
def run(name,args,cwd=OUT,success=0):
 state['current']=name;status()
 with (OUT/(name+'.log')).open('w') as log:
  result=subprocess.run(list(map(str,args)),cwd=cwd,stdout=log,stderr=subprocess.STDOUT,timeout=180)
 assert result.returncode==success,(name,result.returncode)
def small_catalog():
 source='/mnt/nvme1/axiom-scan-empty-owner-release.20261011.233500/postrun/inspect_storage_pool.py'
 spec=importlib.util.spec_from_file_location('small_pool',source);mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
 fd=os.open(OUT/'pool',os.O_RDONLY)
 try:
  info,nodes,_=mod.load_catalog(lambda at,n:os.pread(fd,n,at),128<<20,128<<20)
  result={}
  for node in nodes:
   h=hashlib.sha256()
   for unit,valid in node['allocations']:h.update(os.pread(fd,1<<20,info['data_start_bytes']+unit*(1<<20)))
   result[node['name'].decode()]={k:v for k,v in node.items() if k not in ['name','revision']}
   result[node['name'].decode()]['payload_sha256']=h.hexdigest()
  return result
 finally:os.close(fd)
status()
try:
 while True:
  qualification=json.loads((Q/'qualification-status.json').read_text())
  if qualification['state'] in ['PASS','FAILED']:break
  time.sleep(10)
 assert qualification['state']=='PASS',qualification.get('error')
 with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
  fcntl.flock(lock,fcntl.LOCK_EX)
  state['state']='QUALIFYING_HELPER';status()
  flags=dict(re.findall(r'^(CXX_\w+) = (.*)$',(B/'CMakeFiles/test_database_batch.dir/flags.make').read_text(),re.M))
  for name,source in [('namespace-delete',R/'namespace_delete.cpp'),('namespace-check',R/'namespace_retirement_check.cpp')]:
   obj=OUT/(name+'.o')
   run('compile-'+name,['/usr/bin/c++']+shlex.split(flags['CXX_DEFINES']+' '+flags['CXX_INCLUDES']+' '+flags['CXX_FLAGS'])+['-c',source,'-o',obj],B)
   link=shlex.split((B/'CMakeFiles/test_database_batch.dir/link.txt').read_text())
   link=[str(obj) if x=='CMakeFiles/test_database_batch.dir/tests/test_database_batch.cpp.o' else x for x in link if not x.startswith('-Wl,--dependency-file=')]
   link[link.index('-o')+1]=str(OUT/name);run('link-'+name,link,B)
  root=str(OUT/'logical-root');pool=OUT/'pool';helper=OUT/'namespace-delete';check=OUT/'namespace-check';child='child-to-delete'
  run('create',[check,'create',pool,root]);run('reopen-all',[check,'full',pool,root]);before=small_catalog();save(OUT/'small-before.json',before)
  selected={k:v for k,v in before.items() if k==child or k.startswith(child+'/')}
  manifest={'confirm_namespace':child,'backing':str(pool),'logical_root':root,'capacity_bytes':128<<20,'entries':[{'name':k,'directory':v['directory'],'bytes':v['size']} for k,v in selected.items()]}
  expected=OUT/'small-delete.json';command=[helper,'file',pool,root,child,expected]
  invalid=dict(manifest,confirm_namespace='retained-sibling');save(expected,invalid);run('reject-wrong-identity',command,success=1);assert small_catalog()==before
  invalid=json.loads(json.dumps(manifest));next(x for x in invalid['entries'] if not x['directory'])['bytes']+=1
  save(expected,invalid);run('reject-changed-contents',command,success=1);assert small_catalog()==before
  save(expected,manifest);run('delete-child',command);after=small_catalog()
  assert not any(k==child or k.startswith(child+'/') for k in after)
  assert all(after.get(k)==v for k,v in before.items() if k not in selected)
  run('reopen-retained',[check,'retained',pool,root])
  proof={'state':'PASS','helper':str(helper),'helper_sha256':sha(helper),'source_sha256':sha(R/'namespace_delete.cpp'),'wrong_identity_refused':True,'changed_contents_refused':True,'other_payloads_unchanged':True,'retained_reopen':'PASS','scope':'Small file-pool removal correctness; no benchmark settings or performance claims.'}
  save(OUT/'qualification.json',proof)
  # Reclaim this exact completed, archived experiment only. Other databases,
  # including the original root F and newer candidates, stay byte-addressable.
  packet=R/'relational-durable-v18';runstate=json.loads((packet/'run-status.json').read_text())
  assert runstate['state']=='PASS' and runstate['returncode']==0 and runstate['native_pid']==1089446 and runstate['native_start_ticks']==302923339
  assert not Path('/proc/1089446').exists()
  service=subprocess.check_output(['systemctl','--user','show',runstate['unit'],'-p','MainPID','-p','ActiveState','-p','ExecMainStatus'],text=True)
  assert 'MainPID=0' in service and 'ActiveState=inactive' in service and 'ExecMainStatus=0' in service
  assert json.loads((packet/'summary.json').read_text())['state']=='PASS'
  receipt=json.loads((packet/'archive.json').read_text());assert receipt['state']=='VERIFIED' and sha(receipt['archive'])==receipt['sha256']
  plan=json.loads((packet/'plan.json').read_text());db=Path(plan['argv'][plan['argv'].index('--db')+1]);namespace=db.name
  assert namespace=='axiom-durable-tx-v18.20261021'
  assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==observe.SERIAL
  assert subprocess.run(['sudo','-n','fuser',DEVICE],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
  assert not (packet/'deletion.json').exists()
  original=os.stat(DEVICE);changed=False
  try:
   subprocess.run(['sudo','-n','chown',str(os.getuid()),DEVICE],check=True);changed=True
   subprocess.run(['sudo','-n','chmod','600',DEVICE],check=True)
   before=observe.catalog();save(OUT/'raw-before.json',before)
   retained=json.loads((R/'relational-durable-v21/catalog-after.json').read_text());assert before['nodes']==retained['nodes'],'retained catalog changed before cleanup'
   selected={k:v for k,v in before['nodes'].items() if k==namespace or k.startswith(namespace+'/')}
   assert selected and before['nodes'][namespace]['directory']
   manifest={'confirm_namespace':namespace,'backing':DEVICE,'logical_root':str(db.parent),'capacity_bytes':observe.CAPACITY,'entries':[{'name':k,'directory':v['directory'],'bytes':v['size']} for k,v in selected.items()]}
   save(packet/'delete-manifest.json',manifest);assert sha(helper)==proof['helper_sha256']
   state['state']='REMOVING_ARCHIVED_V18';status()
   run('delete-archived-v18',[helper,'raw',DEVICE,db.parent,namespace,packet/'delete-manifest.json'])
   after=observe.catalog();save(OUT/'raw-after.json',after)
   assert not any(k==namespace or k.startswith(namespace+'/') for k in after['nodes'])
   assert all(after['nodes'].get(k)==v for k,v in before['nodes'].items() if k not in selected)
   deletion={'state':'PASS','namespace':namespace,'removed_entries':len(selected),'other_files_unchanged':True,'archive':receipt,'helper_qualification':proof,'reclaimed_bytes':before['allocated_bytes']-after['allocated_bytes']}
   save(packet/'deletion.json',deletion);state.update(state='PASS',deletion=deletion,free_bytes=observe.CAPACITY-after['info']['data_start_bytes']-after['allocated_bytes'])
  finally:
   if changed:
    rc=subprocess.run(['sudo','-n','chown',f'{original.st_uid}:{original.st_gid}',DEVICE]).returncode
    rc|=subprocess.run(['sudo','-n','chmod',oct(stat.S_IMODE(original.st_mode))[2:],DEVICE]).returncode
    state['permission_restore']='PASS' if rc==0 else 'FAILED'
    assert rc==0,'raw permissions were not restored'
except BaseException as error:
 state.update(state='FAILED',error=repr(error));raise
finally:status()
