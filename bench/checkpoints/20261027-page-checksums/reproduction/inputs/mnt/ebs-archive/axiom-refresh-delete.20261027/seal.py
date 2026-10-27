"""Freeze reproducible launch inputs after code and native-driver qualification."""
import ast, datetime, fcntl, json, os, subprocess
from pathlib import Path
import candidate_guards as guards

P=guards.S
def save(name,value):(P/name).write_text(json.dumps(value,indent=2)+'\n')
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    build=guards.read(P/'benchmark-build.json');q=guards.read(P/'qualification-status.json')
    assert build['state']==q['state']=='PASS'
    guards.verify_sources()
    for path,sha in guards.read(P/'derivation-inputs.json')['sha256'].items():assert guards.digest(path)==sha,path
    for name in ('a5b','e5b'):guards.validate_plan(name)
    for path in P.glob('*.py'):ast.parse(path.read_text(),filename=str(path))
    plan=guards.read(P/'tx/plan.json');binary=plan['argv'][0]
    plan.update(binary_sha256=build['binaries'][binary],state='PREPARED_NOT_LAUNCHED',preserve='Preserve the exact 5905 existing Axiom pool nodes; archive and retire only this isolated candidate namespace.')
    save('tx/plan.json',plan);guards.validate_tx_plan()
    save('native-build.json',dict(build,binary=binary,binary_sha256=build['binaries'][binary]))
    env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')};env.update(plan['environment'])
    checked=subprocess.run(plan['argv']+['--check-config','1'],cwd=P/'tx',env=env,text=True,capture_output=True,timeout=60)
    (P/'tx/build-preflight.jsonl').write_text(checked.stdout);(P/'tx/build-preflight.stderr').write_text(checked.stderr)
    assert checked.returncode==0,'native effective-profile preflight failed'
    config=next(json.loads(line) for line in checked.stdout.splitlines() if json.loads(line).get('event')=='config')
    assert config['engine_config']==guards.read(P/'tx/snapshot_production_profile.json')['engines']['axiom']
    assert config['mixed_profile']==guards.read(P/'tx/relational_mixed_profile.json')
    assert config['records']==999561142 and config['transaction_callers']==96
    launches={}
    for name in ('tx','a5b','e5b'):
        unit='axiom-ycsb-eval-relational-refresh-delete-20261027.service' if name=='tx' else 'axiom-ycsb-eval-static-'+name+'-refresh-delete-20261027.service'
        argv=['systemd-run','--user','--unit='+unit,'--property=WorkingDirectory='+str(P),'--property=StandardOutput=append:'+str(P/name/'controller.log'),'--property=StandardError=append:'+str(P/name/'controller.log'),'/usr/bin/python3','-B',str(P/('run_tx.py' if name=='tx' else 'run_arm.py'))]
        if name!='tx':argv.append(name)
        launches[name]={'unit':unit,'argv':argv,'packet':str(P/name),'state':'PREPARED_NOT_LAUNCHED'}
    save('launch-commands.json',launches)
    names=['candidate_guards.py','run_tx.py','run_arm.py','finish_tx.py','compare.py','monitor.py','seal.py','build_benchmarks.py','qualify.py','plan.json','native-build.json','launch-commands.json','derivation-inputs.json','tx/plan.json','tx/snapshot_production_profile.json','tx/relational_mixed_profile.json']
    names += [name+'/'+file for name in ('a5b','e5b') for file in ('plan.json','workload.properties')]
    save('tooling-manifest.json',{'files':{name:guards.digest(P/name) for name in names}})
    save('execution-selection.json',{'state':'READY','utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'authorization':'User requested fixing deletion without performance regressions; reuse the recorded representative profiles and existing controls. No settings changes or new performance controls.','build_sha256':guards.digest(P/'benchmark-build.json'),'configuration_preflight':'PASS','automatic_advancement':False})
    guards.verify_references()
    print('PASS sealed candidate, exact profiles, source/build provenance and native configuration; no benchmark launched')
