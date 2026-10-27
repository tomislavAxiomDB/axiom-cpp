#!/usr/bin/env python3
"""Reject benchmark drift against the recorded September commands before execution."""
import hashlib,json,shlex,subprocess
from pathlib import Path
R=Path(__file__).resolve().parent
S=R/'ycsb-geometric-size-v24'
def read(path):return json.loads(path.read_text())
def digest(path):return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def validate_plan(name):
    assert name in ['a5b','b5b','c5b','d5b','e5b','f5b']
    packet=S/name;plan=read(packet/'plan.json');letter=name[0].upper()
    baseline=(Path('/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/runs') if letter in 'ABCD'
              else Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs'))/letter
    assert plan['control_packet']==str(baseline)
    assert digest(baseline/'command.txt')==plan['september_command_sha256']
    assert digest(baseline/'environment.txt')==plan['september_environment_sha256']
    original=shlex.split((baseline/'command.txt').read_text())
    expected=list(original)
    expected[0]='/mnt/ebs-archive/axiom-geometric-size-v24-bin/ycsb'
    expected[expected.index('-P')+1]=str(packet/'workload.properties')
    replacement={'axiom.dbpath':str(packet/'logical-db'),
                 'axiom.routing_samples_path':str(packet/'routing-samples.tsv'),
                 'axiom.memory_samples_path':str(packet/'memory-samples.tsv'),
                 'axiom.trlmap_governor_fpr':'0.05'}
    expected=[a.split('=',1)[0]+'='+replacement[a.split('=',1)[0]]
              if '=' in a and a.split('=',1)[0] in replacement else a for a in expected]
    namespace='axiom-ycsb-'+name+'-geometric-v24.20261022'
    expected+=['-p','axiom.storage_namespace='+namespace]
    assert plan['argv']==expected, 'command drift from September plus authorized differences'
    assert plan['namespace']==namespace and plan['packet']==str(packet)
    env=dict(l.split('=',1) for l in (baseline/'environment.txt').read_text().splitlines() if '=' in l)
    env.update(AXIOM_IO_SCHED_MODE='pressure',AXIOM_IO_PRESSURE_FLUSH_EXEMPT='1')
    assert plan['environment']==env, 'environment drift'
    config=next(l.strip() for l in (baseline/'run.log').open() if l.startswith('AXIOM_CONFIG '))
    config=config.replace('trl_governor_fpr=0.025 ','trl_governor_fpr=0.05 ',1)
    assert plan['expected_configuration']==config
    assert 'rolling_bottom=1 ' in config and 'wal=disabled ' in config and 'memory_sample_ms=250 ' in config
    props=Path(original[original.index('-P')+1])
    assert digest(props)==digest(packet/'workload.properties')==plan['properties_sha256']
    assert plan['records']==5000000000
    assert plan['operations']==({'C':500000000,'E':200000000}.get(letter,1000000000))
    assert plan['wal']=='off'
    return plan

def validate_predecessor():
    packet=R/'september-control/a5b'
    state=read(packet/'run-status.json')
    assert state['state']=='FAILED' and state['error']=="InterruptedError('tracked service received signal 15')"
    stop=read(packet/'september-reopen-stop-request.json')
    assert stop['state']=='REOPEN_STOPPED_USER_REQUEST' and stop['consumed'] is True
    assert stop['request_utc']=='2026-10-22T16:33:09Z'
    assert (stop['native_pid'],stop['native_start_ticks'])==(1887513,309681465)
    assert read(packet/'permission-repair.json')['after']==[0,6,432]
    assert (state['unit'],state['controller_pid'],state['started_utc'])==('axiom-ycsb-eval-static-a5b-september-control.service',1849259,'2026-10-22T15:52:11Z')
    assert subprocess.check_output(['systemctl','--user','show',state['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
    for prefix in ('','reopen-'):
        identity=read(packet/(prefix+'native-identity.json'))
        proc=Path('/proc')/str(identity['native_pid'])/'stat'
        assert not proc.exists() or int(proc.read_text().rsplit(')',1)[1].split()[19])!=identity['native_start_ticks']
        if not prefix:assert read(packet/'native-result.json')['returncode']==0
    archive=read(packet/'archive.json')
    assert archive['state']=='VERIFIED' and digest(archive['archive'])==archive['sha256']
    assert read(packet/'summary.json')['state']=='MEASURED_PASS_REOPEN_SKIPPED'
    assert read(packet/'completion.json')['measurement_validation']=='PASS'
    assert read(packet/'historical-validation.json')['validation']=='PASS'
    assert read(packet/'measurement.json')['sharing_validation']['state']=='PASS'
    cleanup=read(packet/'cleanup-final.json')
    assert cleanup['state']=='PASS' and cleanup['permission_restore']=='PASS'
    assert cleanup['retained_entries']==5905 and cleanup['retained_allocated_bytes']==184707710976
    assert read(packet/'deletion.json')['state']=='PASS'

if __name__=='__main__':
    validate_predecessor()
    for name in read(S/'plan.json')['order']:
        plan=validate_plan(name)
        print(name, 'PASS: September settings with pressure scheduler, 5% FPR and isolated result paths.')
