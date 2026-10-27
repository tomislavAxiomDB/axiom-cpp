#!/usr/bin/env python3
"""Show the real-engine half-sized-resident case fails on the qualified v23 core."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import time

P=Path(__file__).resolve().parent
R=P.parent
W=Path('/home/ubuntu/axiom-pressure-service')
B=Path('/mnt/ebs-archive/axiom-durability-build')
read=lambda p:json.loads(p.read_text())
digest=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
assert read(R/'september-control/a5b/cleanup-final.json')['state']=='PASS'
old=read(R/'size-distance-v23/benchmark-build.json')
assert digest(B/'libaxiom_core.a')==old['cores'][str(B/'libaxiom_core.a')]
flags={}
for line in (B/'CMakeFiles/test_rolling_sizing.dir/flags.make').read_text().splitlines():
    if ' = ' in line:
        key,value=line.split(' = ',1);flags[key]=shlex.split(value)
obj=P/'old-core-regression.o'
binary=P/'old-core-regression'
assert not binary.exists()
environment=os.environ.copy();environment['TMPDIR']=str(P/'tmp')
steps=[]
def run(name,argv):
    begin=time.monotonic()
    with (P/(name+'.log')).open('w') as out:
        result=subprocess.run(argv,cwd=B,env=environment,stdout=out,stderr=subprocess.STDOUT)
    steps.append(dict(name=name,argv=argv,returncode=result.returncode,seconds=time.monotonic()-begin))
    return result.returncode
compile_args=['/usr/bin/c++',*flags['CXX_DEFINES'],*flags['CXX_INCLUDES'],*flags['CXX_FLAGS'],
              '-c',str(W/'tests/test_rolling_sizing.cpp'),'-o',str(obj)]
assert run('compile-old-core',compile_args)==0
link=shlex.split((B/'CMakeFiles/test_rolling_sizing.dir/link.txt').read_text())
link=[str(obj) if x=='CMakeFiles/test_rolling_sizing.dir/tests/test_rolling_sizing.cpp.o'
      else str(binary) if x=='test_rolling_sizing' else x
      for x in link if not x.startswith('-Wl,--dependency-file=')]
assert run('link-old-core',link)==0
code=run('old-core-regression',[str(binary),'--size-distance'])
text=(P/'old-core-regression.log').read_text()
assert code==1 and 'normally sized resident was selected for mandatory growth' in text
assert 'half-sized-peers' in text, 'failure occurred before the new regression case'
result=dict(state='EXPECTED_REGRESSION_REPRODUCED',returncode=code,
            reason='The v23 engine selects the half-sized resident for mandatory rewriting despite a free destination slot.',
            core_sha256=digest(B/'libaxiom_core.a'),steps=steps)
(P/'old-core-regression.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(result),flush=True)
