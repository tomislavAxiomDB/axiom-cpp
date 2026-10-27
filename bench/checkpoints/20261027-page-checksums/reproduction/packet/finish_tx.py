"""Preserve all TX evidence and retire only this completed candidate namespace."""
import fcntl, json, os, shutil, stat, subprocess, sys
sys.dont_write_bytecode=True
import candidate_guards as guards
sys.path.insert(0,str(guards.R))
import run_ycsb_pipeline_profile_v32 as lifecycle

P=guards.S/'tx'; DEVICE='/dev/nvme2n1'
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    guards.verify_references();plan=guards.validate_tx_plan()
    result=guards.read(P/'run-status.json')
    assert result['state']==result['permission_restore']=='PASS' and result['returncode']==0
    assert result['unit']=='axiom-ycsb-eval-relational-page-checksums-20261027.service'
    guards.require_gone(result)
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'-p','MainPID','--value'],text=True).strip()=='0'
    guards.preflight_host()
    for source,name in [(guards.S/'candidate-manifest.json','source-manifest.json'),(guards.S/'qualification-status.json','qualification.json'),(guards.S/'native-build.json','native-build.json')]:shutil.copy2(source,P/name)
    lifecycle.PRESERVE=guards.S/'archives'
    lifecycle.archive_packet(P,'relational-page-checksums-20261027-completed')
    db=guards.Path(plan['argv'][plan['argv'].index('--db')+1]);namespace=db.name
    assert namespace=='axiom-durable-tx-page-checksums.20261027'
    expected=guards.read(P/'catalog-before.json');guards.validate_initial_catalog(expected)
    original=os.stat(DEVICE)
    env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')};env.update(plan['environment'])
    cleanup={'state':'RUNNING','namespace':namespace,'started_utc':lifecycle.observe.utc()}
    try:
        subprocess.run(['sudo','-n','chown',str(os.getuid()),DEVICE],check=True)
        subprocess.run(['sudo','-n','chmod','600',DEVICE],check=True)
        before=json.loads(json.dumps(lifecycle.idle_catalog()))
        other={k:v for k,v in before['nodes'].items() if k!=namespace and not k.startswith(namespace+'/')}
        assert other==expected['nodes']
        lifecycle.delete_child(namespace,str(db.parent),P,env)
        after=json.loads(json.dumps(lifecycle.idle_catalog()));guards.validate_initial_catalog(after)
        cleanup.update(state='PASS',retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'],other_files_unchanged=True)
    except BaseException as error:
        cleanup.update(state='FAILED',error=repr(error));raise
    finally:
        rc=subprocess.run(['sudo','-n','chown',f'{original.st_uid}:{original.st_gid}',DEVICE]).returncode
        rc|=subprocess.run(['sudo','-n','chmod','660',DEVICE]).returncode
        now=os.stat(DEVICE)
        cleanup['permission_restore']='PASS' if rc==0 and (now.st_uid,now.st_gid,stat.S_IMODE(now.st_mode))==(0,6,0o660) else 'FAILED'
        if cleanup['permission_restore']!='PASS':cleanup['state']='FAILED'
        cleanup['finished_utc']=lifecycle.observe.utc();lifecycle.save(P/'cleanup-final.json',cleanup)
    assert cleanup['state']=='PASS';print(json.dumps(cleanup))
