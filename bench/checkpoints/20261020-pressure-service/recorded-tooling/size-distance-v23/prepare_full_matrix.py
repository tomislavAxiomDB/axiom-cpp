#!/usr/bin/env python3
"""Prepare the requested full rerun; execution remains blocked on accepted TX."""
import json,shutil
from pathlib import Path
P=Path(__file__).resolve().parent;R=P.parent;S=R/'ycsb-size-distance-v23-full5b';OLD=R/'ycsb-rolling-pressure-5b'
S.mkdir(exist_ok=False)
order=['a5b','b5b','c5b','d5b','e5b','f5b']
for name in order:
 p=S/name;p.mkdir();plan=json.loads((OLD/name/'plan.json').read_text())
 argv=[a.replace(str(OLD/name),str(p)) for a in plan['argv']];argv[0]='/mnt/ebs-archive/axiom-size-distance-v23-bin/ycsb'
 namespace='axiom-ycsb-'+name+'-size-v23-full.20261022';argv=[('axiom.storage_namespace='+namespace) if a.startswith('axiom.storage_namespace=') else a for a in argv]
 plan.update(argv=argv,namespace=namespace,packet=str(p),authorization=str(R/'size-relative-growth-direction.json'),candidate='size-distance-v23',state='PREPARED_NOT_LAUNCHED')
 (p/'plan.json').write_text(json.dumps(plan,indent=2)+'\n');shutil.copy2(OLD/name/'workload.properties',p/'workload.properties')
(S/'plan.json').write_text(json.dumps({'order':order,'records':5000000000,'wal':'off','authorization':str(R/'size-relative-growth-direction.json'),'prerequisite':'Accepted A/E checks and synchronous TX, with validated completion and archived/retired children.','purpose':'The explicitly requested full A-F rerun, separate from acceptance runs.'},indent=2)+'\n')
s=(R/'validate_size_distance_v23_plan.py').read_text().replace("S=R/'ycsb-size-distance-v23'","S=R/'ycsb-size-distance-v23-full5b'").replace("'-size-v23.20261022'","'-size-v23-full.20261022'")
a=s.index('def validate_predecessor():');b=s.index("if __name__=='__main__':",a)
s=s[:a]+'''def validate_predecessor():
    for name in ('a5b','e5b'):
        p=R/'ycsb-size-distance-v23'/name
        assert read(p/'acceptance.json')['state']=='ACCEPTED'
        assert read(p/'run-status.json')['state']=='PASS'
        assert read(p/'deletion.json')['state']=='PASS'
    p=R/'relational-durable-v23';result=read(p/'run-status.json')
    assert read(p/'acceptance.json')['state']=='ACCEPTED'
    assert result['state']=='PASS' and result['returncode']==0 and result['permission_restore']=='PASS'
    assert result['unit']=='axiom-ycsb-eval-relational-durable-v23.service'
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'--property=MainPID','--value'],text=True).strip()=='0'
    proc=Path('/proc')/str(result['native_pid'])
    assert not proc.exists() or int((proc/'stat').read_text().rsplit(')',1)[1].split()[19])!=result['native_start_ticks']
    archive=read(p/'archive.json');assert archive['state']=='VERIFIED' and digest(archive['archive'])==archive['sha256']
    cleanup=read(p/'cleanup-final.json')
    assert cleanup['state']=='PASS' and cleanup['permission_restore']=='PASS'
    assert cleanup['retained_entries']==5905 and cleanup['retained_allocated_bytes']==184707710976
    assert read(p/'deletion.json')['state']=='PASS'

'''+s[b:]
(R/'validate_size_distance_v23_full_plan.py').write_text(s)
print('Prepared full A-F plans and independent configuration/prerequisite validator. Nothing launched.')
