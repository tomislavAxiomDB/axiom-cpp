import datetime,hashlib,json,tarfile
from pathlib import Path
R=Path('/mnt/nvme1/axiom-pressure-service.20261020');P=R/'profiling-v31'
D=Path('/home/ubuntu/axiom-pressure-service-results.20261020');C=Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')
assert json.loads((R/'ycsb-profiling-v31/a5b/run-status.json').read_text())['state']=='PASS'
archive=D/'profiling-v31-evidence.tar.gz';assert not archive.exists()
def digest(p):
 h=hashlib.sha256()
 with p.open('rb') as f:
  for b in iter(lambda:f.read(1<<20),b''):h.update(b)
 return h.hexdigest()
files=sorted(f for f in P.rglob('*') if f.is_file() and '__pycache__' not in f.parts)
hashes={str(f.relative_to(P)):digest(f) for f in files}
with tarfile.open(archive,'w:gz',compresslevel=1) as out:
 for f in files:out.add(f,arcname=str(f.relative_to(P)),recursive=False)
with tarfile.open(archive,'r:gz') as src:
 for m in src:
  assert hashlib.sha256(src.extractfile(m).read()).hexdigest()==hashes[m.name],m.name
receipt={'state':'VERIFIED','utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'archive':str(archive),'sha256':digest(archive),'source':str(P),'files':hashes,'bytes':archive.stat().st_size,'note':'Diagnostic profiles plus frozen staged source/reviews and original-protocol negative test. Future qualification/candidate evidence is separate.'}
for f in [P/'evidence-archive.json',C/'profiling-v31-evidence-archive.json',D/'profiling-v31-evidence-archive.json']:f.write_text(json.dumps(receipt,indent=2)+'\n')
