#!/usr/bin/env python3
"""Reject benchmark drift against the recorded September commands before execution."""
import hashlib,json,shlex,subprocess,sys
from pathlib import Path
P=Path(__file__).resolve().parent
R=P.parent.parent
F=P.parent/'followups'
sys.dont_write_bytecode=True
sys.path.insert(0,str(F))
import followup_guards as prior
S=P
def read(path):return json.loads(path.read_text())
def digest(path):return prior.digest(path)

def validate_plan(name):
    assert name in ['a5b','b5b','c5b','d5b','e5b','f5b']
    series=read(S/'plan.json')
    assert series['order']==['a5b','b5b','c5b','d5b','e5b','f5b']
    assert series['automatic_advancement'] is True and series['fresh_dataset_each_arm'] is True
    assert series['records']==5000000000 and series['wal']=='off'
    assert series['operations']=={'A':1000000000,'B':1000000000,'C':500000000,'D':1000000000,'E':200000000,'F':1000000000}
    packet=S/name;plan=read(packet/'plan.json');letter=name[0].upper()
    assert plan['name']==name and plan['workload']==letter
    assert series['binary']==plan['argv'][0]
    baseline=(Path('/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/runs') if letter in 'ABCD'
              else Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs'))/letter
    assert plan['control_packet']==str(baseline)
    assert digest(baseline/'command.txt')==plan['september_command_sha256']
    assert digest(baseline/'environment.txt')==plan['september_environment_sha256']
    original=shlex.split((baseline/'command.txt').read_text())
    expected=list(original)
    expected[0]='/mnt/ebs-archive/axiom-pipeline-profile-v32-bin/ycsb'
    expected[expected.index('-P')+1]=str(packet/'workload.properties')
    replacement={'axiom.dbpath':str(packet/'logical-db'),
                 'axiom.routing_samples_path':str(packet/'routing-samples.tsv'),
                 'axiom.memory_samples_path':str(packet/'memory-samples.tsv'),
                 'axiom.trlmap_governor_fpr':'0.05'}
    expected=[a.split('=',1)[0]+'='+replacement[a.split('=',1)[0]]
              if '=' in a and a.split('=',1)[0] in replacement else a for a in expected]
    namespace='axiom-ycsb-'+name+'-pipeline-profile-v32-full.20261023'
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
    inherited=R/'ycsb-size-distance-v23-full5b'/name/'plan.json'
    inputs=read(P/'derivation-inputs.json')
    assert digest(inherited)==inputs['sha256'][str(inherited)]
    assert plan['headroom']==read(inherited)['headroom'], 'inherited raw capacity check changed'
    assert plan['acknowledgement']==read(inherited)['acknowledgement']
    return plan

def verify_references():
    inputs=read(P/'derivation-inputs.json')
    for path in [R/'run_ycsb_pipeline_profile_v32.py', F/'followup_guards.py', R/'source-v32-manifest.json', P.parent/'benchmark-build.json']:
        assert digest(path)==inputs['sha256'][str(path)], 'inherited tooling/source changed: '+str(path)
    return prior.verify_sources()

def verified_archive(packet):
    archive=read(packet/'archive.json')
    assert archive['state']=='VERIFIED' and digest(archive['archive'])==archive['sha256']

def validate_predecessor():
    prior.validate_tx_predecessors()
    packet=F/'tx';result=read(packet/'run-status.json')
    assert read(packet/'acceptance.json')['state']=='ACCEPTED', 'original synchronous TX not accepted'
    assert result['state']=='PASS' and result['returncode']==0 and result['permission_restore']=='PASS'
    assert result['unit']=='axiom-ycsb-eval-relational-durable-v32.service'
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'-p','MainPID','--value'],text=True).strip()=='0'
    prior.require_gone(result)
    tx=prior.validate_tx_plan();built=read(F/'native-build.json')
    assert built['state']=='PASS' and built['binary_sha256']==tx['binary_sha256']==digest(tx['argv'][0])
    assert read(packet/'summary.json')['state']=='PASS'
    assert json.loads((packet/'validation.log').read_text())['status']=='PASS'
    verified_archive(packet)
    cleanup=read(packet/'cleanup-final.json')
    assert cleanup['state']=='PASS' and cleanup['permission_restore']=='PASS'
    assert cleanup['retained_entries']==5905 and cleanup['retained_allocated_bytes']==184707710976
    assert read(packet/'deletion.json')['state']=='PASS'

def validate_completed_arm(name):
    plan=validate_plan(name)
    packet=S/name;result=read(packet/'run-status.json')
    assert result['state']=='PASS' and result['permission_restore']=='PASS'
    assert result['unit']=='axiom-ycsb-eval-static-'+name+'-pipeline-profile-v32-full5b.service'
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'-p','MainPID','--value'],text=True).strip()=='0'
    for prefix in ('','reopen-'):
        prior.require_gone(read(packet/(prefix+'native-identity.json')))
        assert read(packet/(prefix+'native-result.json'))['returncode']==0
    summary=read(packet/'summary.json')
    assert summary['state']=='PASS' and summary['exit_status']==0 and summary['reopen']=='PASS'
    assert summary['retained_files_unchanged'] is True and not summary['errors']
    assert summary['effective_configuration']==plan['expected_configuration']
    assert summary['phases']['load']['operations']==plan['records']
    assert summary['phases']['run']['operations']==plan['operations']
    assert summary['sharing_validation']['state']=='PASS'
    verified_archive(packet)
    if name!='f5b':
        deleted=read(packet/'deletion.json')
        assert deleted['state']=='PASS' and deleted['other_files_unchanged'] is True
    return summary

def validate_arm_predecessor(name):
    validate_predecessor()
    order=read(S/'plan.json')['order'];index=order.index(name)
    if index:
        validate_completed_arm(order[index-1])

if __name__=='__main__':
    for name in read(S/'plan.json')['order']:
        validate_plan(name)
    print('PASS: six exact September plans with authorized pressure/FPR differences; no predecessor acceptance or launch implied.')
