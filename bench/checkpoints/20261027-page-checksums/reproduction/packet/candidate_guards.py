"""Freeze candidate/configuration identity before any representative database is opened."""
from pathlib import Path
import hashlib, json, os, stat, subprocess

S = Path(__file__).resolve().parent
P = S / 'a5b'
R = Path('/mnt/nvme1/axiom-pressure-service.20261020')
W = Path('/home/ubuntu/axiom-pressure-service')
REFERENCES = {'a5b': R/'pipeline-4x-rssmatch-a-v37/a5b',
              'e5b': R/'pipeline-4x-rssmatch-e-v37/followups/e5b',
              'tx': R/'pipeline-profile-v32/followups/tx'}
def read(path): return json.loads(Path(path).read_text())
def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for chunk in iter(lambda: f.read(1024*1024), b''): h.update(chunk)
    return h.hexdigest()
def verify_sources():
    manifest = read(S/'candidate-manifest.json')
    assert manifest['source'] == str(W)
    for name, sha in manifest['files'].items():
        assert digest(W/name) == sha, 'working source drift: '+name
        assert digest(Path(manifest['snapshot'])/name) == sha, 'frozen source drift: '+name
def verify_references():
    for path, sha in read(S/'derivation-inputs.json')['sha256'].items():
        assert digest(path) == sha, 'inherited input drift: '+path
    for name, sha in read(S/'tooling-manifest.json')['files'].items():
        assert digest(S/name) == sha, 'candidate tooling drift: '+name
    build = read(S/'benchmark-build.json')
    q = read(S/'qualification-status.json')
    assert build['state'] == q['state'] == 'PASS'
    assert all(x['returncode'] == 0 for report in (build,q) for x in report['steps'])
    assert build['source_manifest_sha256'] == digest(S/'candidate-manifest.json')
    assert build['qualification_sha256'] == digest(S/'qualification-status.json')
    assert read(S/'execution-selection.json')['build_sha256'] == digest(S/'benchmark-build.json')
    for path, sha in build['binaries'].items(): assert digest(path) == sha
    verify_sources()
def expected_kv(name):
    base = read(REFERENCES[name]/'plan.json')
    packet = S/name
    namespace = 'axiom-ycsb-'+name+'-page-checksums.20261027'
    replacements = {'axiom.dbpath':str(packet/'logical-db'),
                    'axiom.routing_samples_path':str(packet/'routing-samples.tsv'),
                    'axiom.memory_samples_path':str(packet/'memory-samples.tsv'),
                    'axiom.storage_namespace':namespace}
    expected = base.copy()
    argv = [arg.partition('=')[0]+'='+replacements[arg.partition('=')[0]] if arg.partition('=')[0] in replacements else arg for arg in base['argv']]
    argv[0] = str(S/'bin/ycsb'); argv[argv.index('-P')+1] = str(packet/'workload.properties')
    expected.update(argv=argv,packet=str(packet),namespace=namespace,candidate='page-checksums',derived_from=str(REFERENCES[name]/'plan.json'),state='PREPARED_NOT_LAUNCHED')
    return expected
def validate_plan(name):
    assert name in ('a5b','e5b')
    plan = read(S/name/'plan.json')
    assert plan == expected_kv(name), 'benchmark profile drift'
    assert digest(S/name/'workload.properties') == plan['properties_sha256']
    return plan
def validate_tx_plan():
    base = read(REFERENCES['tx']/'plan.json'); plan = read(S/'tx/plan.json')
    argv = base['argv'].copy(); argv[0] = str(S/'bin/axiom-relational-mixed')
    replacements = {'--db':str(Path(base['argv'][base['argv'].index('--db')+1]).parent/'axiom-durable-tx-page-checksums.20261027'),
                    '--profile-lock':str(S/'tx/snapshot_production_profile.json'),
                    '--mixed-profile':str(S/'tx/relational_mixed_profile.json')}
    for key, value in replacements.items(): argv[argv.index(key)+1] = value
    assert plan['argv'] == argv and plan['environment'] == base['environment'], 'TX profile drift'
    for name in ('snapshot_production_profile.json','relational_mixed_profile.json'):
        assert digest(S/'tx'/name) == digest(REFERENCES['tx']/name), name
    assert plan['source'] == str(W) and plan['binary_sha256'] == digest(argv[0])
    reference = read(REFERENCES['tx']/'summary.json')
    assert plan['baseline'] == str(REFERENCES['tx']/'summary.json')
    assert plan['baseline_committed_s'] == reference['committed_s']
    assert plan['baseline_peak_rss_kib'] == reference['peak_rss_kib']
    return plan
def require_gone(result):
    for prefix in ('controller','native'):
        pid=result.get(prefix+'_pid'); ticks=result.get(prefix+'_start_ticks')
        if pid is None: continue
        path=Path('/proc')/str(pid)/'stat'
        assert not path.exists() or (ticks is not None and int(path.read_text().rsplit(')',1)[1].split()[19])!=ticks), 'predecessor process still exists'
def preflight_host():
    assert read(S/'execution-selection.json')['state']=='READY'
    assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip()=='AWS648C7147E0B6DA632'
    assert not list(Path('/sys/class/block/nvme2n1/holders').iterdir()), 'raw-device holder remains'
    current=os.stat('/dev/nvme2n1')
    assert (current.st_uid,current.st_gid,stat.S_IMODE(current.st_mode))==(0,6,0o660)
    assert subprocess.run(['pgrep','-x','ycsb'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
    assert subprocess.run(['pgrep','-f',r'(^|/)axiom-relational-mixed( |$)'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
    assert subprocess.run(['sudo','-n','fuser','/dev/nvme2n1'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode==1
def validate_tx_predecessors():
    verify_references(); preflight_host()
    baseline=read(REFERENCES['tx']/'run-status.json')
    assert baseline['state']==baseline['permission_restore']=='PASS'; require_gone(baseline)
    assert read(REFERENCES['tx']/'cleanup-final.json')['state']=='PASS'
def validate_arm_predecessor(name):
    verify_references(); preflight_host(); validate_plan(name)
    previous=S/('tx' if name=='a5b' else 'a5b')
    result=read(previous/'run-status.json')
    assert result['state']==result['permission_restore']=='PASS'; require_gone(result)
    assert read(previous/'acceptance.json')['state']=='ACCEPTED_FOR_NEXT_GATE'
    assert read(previous/'deletion.json')['state']=='PASS'
    assert subprocess.check_output(['systemctl','--user','show',result['unit'],'-p','MainPID','--value'],text=True).strip()=='0'
def validate_initial_catalog(catalog):
    expected=read(REFERENCES['e5b']/'catalog-before.json')
    assert len(catalog['nodes'])==len(expected['nodes'])==5905
    assert catalog['allocated_bytes']==expected['allocated_bytes']==184707710976
    assert json.loads(json.dumps(catalog['nodes']))==expected['nodes'], 'retained catalog changed'
