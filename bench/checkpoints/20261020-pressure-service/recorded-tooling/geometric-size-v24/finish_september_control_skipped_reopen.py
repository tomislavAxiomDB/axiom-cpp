#!/usr/bin/env python3
"""Retire only the verified, completed September control's child database."""
import fcntl
import json
import os
from pathlib import Path
import stat
import subprocess
import run_ycsb_size_distance_v23_full as runner

R=Path(__file__).resolve().parent
P=R/'september-control/a5b'
D='/dev/nvme2n1'
read=lambda p:json.loads(p.read_text())

def main():
    lock=open('/mnt/nvme1/.axiom-benchmark.lock','a')
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    result=read(P/'run-status.json');plan=read(P/'plan.json')
    assert result['state']=='FAILED' and result['error']=="InterruptedError('tracked service received signal 15')"
    stop=read(P/'september-reopen-stop-request.json')
    assert stop['state']=='REOPEN_STOPPED_USER_REQUEST' and stop['consumed'] is True
    assert stop['request_utc']=='2026-10-22T16:33:09Z' and stop['native_pid']==1887513 and stop['native_start_ticks']==309681465
    assert read(P/'permission-repair.json')['after']==[0,6,432]
    assert (result['unit'],result['controller_pid'],result['started_utc']) == (
        'axiom-ycsb-eval-static-a5b-september-control.service',1849259,'2026-10-22T15:52:11Z')
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
    identity=read(P/'native-identity.json')
    assert identity == {'native_pid':1849309,'native_start_ticks':309473743}
    for prefix in ('','reopen-'):
        identity=read(P/(prefix+'native-identity.json'))
        proc=Path('/proc')/str(identity['native_pid'])/'stat'
        assert not proc.exists() or int(proc.read_text().rsplit(')',1)[1].split()[19])!=identity['native_start_ticks']
        if not prefix:assert read(P/'native-result.json')['returncode']==0
    assert runner.digest(plan['argv'][0])==plan['binary_sha256']
    assert read(P/'summary.json')['state']=='MEASURED_PASS_REOPEN_SKIPPED'
    assert read(P/'historical-validation.json')['validation']=='PASS'
    assert read(P/'measurement.json')['sharing_validation']['state']=='PASS'
    if not (P/'archive.json').exists():runner.archive_packet(P,'kv-a5b-september-control-reopen-skipped')
    archive=read(P/'archive.json')
    assert archive['state']=='VERIFIED' and runner.digest(archive['archive'])==archive['sha256']
    assert subprocess.run(['sudo','-n','fuser',D],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
    assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()==runner.observe.SERIAL
    original=os.stat(D)
    assert (original.st_uid,original.st_gid,stat.S_IMODE(original.st_mode))==(0,6,0o660)
    namespace=plan['namespace']
    assert namespace=='axiom-september-control-a5b.20261022'
    logical_root=next(a.split('=',1)[1] for a in plan['argv'] if a.startswith('axiom.dbpath='))
    expected=read(P/'catalog-before.json')
    assert len(expected['nodes'])==5905 and expected['allocated_bytes']==184707710976
    env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
    env.update(plan['environment'])
    cleanup={'state':'RUNNING','namespace':namespace,'started_utc':runner.observe.utc(),'archive':archive}
    try:
        subprocess.run(['sudo','-n','chown',str(os.getuid()),D],check=True)
        subprocess.run(['sudo','-n','chmod','600',D],check=True)
        before=json.loads(json.dumps(runner.idle_catalog()))
        other={k:v for k,v in before['nodes'].items() if k!=namespace and not k.startswith(namespace+'/')}
        assert other==expected['nodes']
        selected={k:v for k,v in before['nodes'].items() if k==namespace or k.startswith(namespace+'/')}
        assert selected and before['nodes'][namespace]['directory']
        manifest={'confirm_namespace':namespace,'backing':D,'logical_root':logical_root,'capacity_bytes':runner.observe.CAPACITY,'entries':[{'name':k,'directory':v['directory'],'bytes':v['size']} for k,v in selected.items()]}
        runner.save(P/'delete-manifest.json',manifest)
        helper='/mnt/ebs-archive/axiom-durability-ycsb-final/namespace-delete'
        assert runner.digest(helper)==read(R/'benchmark-build-durability-final.json')['binaries'][helper]
        with (P/'delete.log').open('w') as log:
            q=subprocess.run([helper,'raw',D,logical_root,namespace,str(P/'delete-manifest.json')],env=env,stdout=log,stderr=subprocess.STDOUT)
        assert q.returncode==0
        cleanup['removed_entries']=len(selected)
        after=json.loads(json.dumps(runner.idle_catalog()))
        assert after['nodes']==expected['nodes'] and after['allocated_bytes']==expected['allocated_bytes']
        cleanup.update(state='PASS',retained_entries=len(after['nodes']),retained_allocated_bytes=after['allocated_bytes'],other_files_unchanged=True)
        runner.save(P/'deletion.json',cleanup)
    except BaseException as error:
        cleanup.update(state='FAILED',error=repr(error));raise
    finally:
        rc=subprocess.run(['sudo','-n','chown','0:6',D]).returncode
        rc|=subprocess.run(['sudo','-n','chmod','660',D]).returncode
        now=os.stat(D)
        cleanup['permission_restore']='PASS' if rc==0 and (now.st_uid,now.st_gid,stat.S_IMODE(now.st_mode))==(0,6,0o660) else 'FAILED'
        if cleanup['permission_restore']!='PASS':cleanup['state']='FAILED'
        cleanup['finished_utc']=runner.observe.utc();runner.save(P/'cleanup-final.json',cleanup)
    assert cleanup['state']=='PASS'
    print(json.dumps(cleanup),flush=True)

if __name__=='__main__':
    main()
