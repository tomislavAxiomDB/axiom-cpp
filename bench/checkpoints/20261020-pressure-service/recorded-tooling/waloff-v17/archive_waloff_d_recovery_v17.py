#!/usr/bin/env python3
"""Archive the original failed D validation and the separately successful v17 recovery."""
import datetime, fcntl, hashlib, json, pathlib, shutil, tarfile
R=pathlib.Path(__file__).resolve().parent
P=pathlib.Path('/home/ubuntu/axiom-pressure-service-results.20261020')
C=pathlib.Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')
def read(p): return json.loads((R/p).read_text())
def digest(p):
    with pathlib.Path(p).open('rb') as f: return hashlib.file_digest(f,'sha256').hexdigest()
with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    assert read('waloff-v16-status.json')['state']=='FAILED'
    assert read('completion-kv-waloff-d-v16.json')['state']=='FAILED'
    assert read('kv-waloff-d-v16-reopen/status.json')['state']=='FAILED'
    assert read('kv-waloff-d-v17-recovery/status.json')['state']=='PASS'
    assert read('validation-v17.json')['state']=='PASS'
    summary=read('kv-waloff-d-v16-summary.json')
    assert summary['exit_status']==0 and not summary['errors']
    assert summary['phases']['load']['operations']==summary['phases']['run']['operations']==1000000000
    catalog=read('kv-waloff-d-v17-recovered-pool-evidence/receipt.json')
    assert catalog['state']=='PRESERVED'
    archive=P/'kv-waloff-d-v16-failure-v17-recovery.tar.gz'
    assert not archive.exists()
    inputs=[str(pathlib.Path(summary['packet']).relative_to(R)),
        'kv-waloff-d-v16-summary.json','preparation-waloff-d-v16.json',
        'completion-kv-waloff-d-v16.json','kv-waloff-d-v16-reopen',
        'kv-waloff-d-v16-failed-pool-evidence','kv-waloff-d-v17-recovered-pool-evidence',
        'kv-waloff-d-v17-recovery','waloff-d-v16-reopen-diagnostic',
        'waloff-v16-status.json','waloff-v16-blocker.json','waloff-v16-plan.json',
        'source-v16-manifest.json','source-v17-manifest.json','source-v17.patch',
        'benchmark-build-v16.json','benchmark-build-v17.json','validation-v17.json',
        'build-journal-handoff-v17.py','qualify-journal-handoff-v17.py',
        'preserve_failed_waloff_d_v16.py','preserve_recovered_waloff_d_v17.py',
        'recover_waloff_d_v17.py','archive_waloff_d_recovery_v17.py',
        'journal-handoff-checks-v17/ctest.log','journal-handoff-checks-v17/ctest.xml',
        'journal-handoff-checks-v17/CTestTestfile.cmake']
    inputs += [str(p.relative_to(R)) for p in sorted((R/'journal-handoff-regression').iterdir()) if p.suffix in ('.json','.log','.py','.cpp')]
    with tarfile.open(archive,'w:gz',compresslevel=1) as tar:
        for name in inputs: tar.add(R/name,arcname=name)
    hashes={}
    with tarfile.open(archive,'r:gz') as tar:
        for member in tar:
            if member.isfile():
                observed=hashlib.sha256(tar.extractfile(member).read()).hexdigest()
                assert observed==digest(R/member.name),member.name
                hashes[member.name]=observed
    receipt=dict(state='VERIFIED',archive=str(archive),sha256=digest(archive),bytes=archive.stat().st_size,
        catalog_sha256=catalog['catalog_sha256'],verified_files=len(hashes),files=hashes,
        original_reopen='FAILED',corrected_recovery='PASS',
        finished_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        note='D throughput measured with v16; original separate reopen deadlocked and remains FAILED. Corrected v17 recovered the same database, verified10000 reads and exited normally. This archive preserves failure and recovery; it does not turn original v16 validation into a pass.')
    for folder in [R,P,C]: (folder/'waloff-d-v17-recovery-archive.json').write_text(json.dumps(receipt,indent=2)+'\n')
    print(json.dumps({k:v for k,v in receipt.items() if k!='files'}),flush=True)
