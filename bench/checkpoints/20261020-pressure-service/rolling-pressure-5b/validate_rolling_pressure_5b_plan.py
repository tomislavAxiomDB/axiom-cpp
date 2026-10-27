#!/usr/bin/env python3
"""Reject benchmark drift against the recorded September commands before execution."""
import hashlib,json,shlex,subprocess
from pathlib import Path
R=Path(__file__).resolve().parent
S=R/'ycsb-rolling-pressure-5b'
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
    expected[0]='/mnt/ebs-archive/axiom-durability-ycsb-final/ycsb'
    expected[expected.index('-P')+1]=str(packet/'workload.properties')
    replacement={'axiom.dbpath':str(packet/'logical-db'),
                 'axiom.routing_samples_path':str(packet/'routing-samples.tsv'),
                 'axiom.memory_samples_path':str(packet/'memory-samples.tsv'),
                 'axiom.trlmap_governor_fpr':'0.05'}
    expected=[a.split('=',1)[0]+'='+replacement[a.split('=',1)[0]]
              if '=' in a and a.split('=',1)[0] in replacement else a for a in expected]
    namespace='axiom-ycsb-'+name+'-rolling.20261022'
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
    packet=R/'ycsb-durability-waloff-final/b5b'
    stopped=read(packet/'stop-receipt.json')
    assert stopped['state']=='STOPPED_INCOMPLETE' and stopped['consumed'] is True
    assert stopped['stop_helper_returncode']==0 and stopped['request_utc']=='2026-10-22T05:17:58Z'
    assert (stopped['controller_pid'],stopped['native_pid'],stopped['native_start_ticks'])==(1439773,1439850,305662871)
    assert stopped['unit']=='axiom-ycsb-eval-static-b5b-durability-waloff-final.service'
    assert stopped['tracked_status']==str(packet/'tracked-service.status')
    state=read(packet/'run-status.json')
    assert state['state']=='FAILED' and state['controller_pid']==stopped['controller_pid']
    assert state['error']=="InterruptedError('tracked service received signal 15')"
    assert state['permission_restore']=='PASS' and state['started_utc']<stopped['request_utc']
    for pid in (1439773,1439850,1395479):assert not Path('/proc',str(pid)).exists()
    assert subprocess.check_output(['systemctl','--user','show',stopped['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
    assert read(packet/'summary.json')['state']=='STOPPED_INCOMPLETE'
    archive=read(packet/'archive.json')
    assert archive['state']=='VERIFIED' and digest(archive['archive'])==archive['sha256']
    cleanup=read(packet/'cleanup-final.json')
    assert cleanup['state']=='PASS' and cleanup['permission_restore']=='PASS' and cleanup['retained_entries']==5905
    assert cleanup['retained_allocated_bytes']==184707710976
    assert read(packet/'deletion.json')['state']=='PASS'

if __name__=='__main__':
    validate_predecessor()
    for name in read(S/'plan.json')['order']:
        plan=validate_plan(name)
        print(name, 'PASS: September settings with pressure scheduler, 5% FPR and isolated result paths.')
