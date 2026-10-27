#!/usr/bin/env python3
"""Check restored admission against the already-qualified engine library."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import time
from capacity_model import derive, capacity

P = Path(__file__).resolve().parent
R = P.parent
B = Path('/mnt/ebs-archive/axiom-durability-build')
W = '/home/ubuntu/axiom-pressure-service'
SOURCE = str(R/'source-v29')
state = {'state': 'RUNNING', 'checks': [], 'basis': 'Exact v29 qualified engine library; no engine rebuild.'}

def save():
    (P/'capacity-verification.json').write_text(json.dumps(state, indent=2)+'\n')

def run(name, argv):
    started = time.monotonic()
    q = subprocess.run(argv, cwd=B, text=True, capture_output=True,
        env={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_')})
    (P/(name+'.log')).write_text(q.stdout+q.stderr)
    state['checks'].append(dict(name=name, argv=argv, returncode=q.returncode,
                                seconds=time.monotonic()-started, output=q.stdout.strip()))
    save()
    if q.returncode: raise RuntimeError(name+' failed; see retained log')

try:
    save()
    build=json.loads((R/'partition-result-alignment-v29/benchmark-build.json').read_text())
    digest=lambda p:hashlib.sha256(Path(p).read_bytes()).hexdigest()
    assert build['state']=='PASS'
    for path,sha in {**build['binaries'],**build['cores']}.items(): assert digest(path)==sha
    flags={}
    for line in (B/'CMakeFiles/test_memtable_slot_storage.dir/flags.make').read_text().splitlines():
        if ' = ' in line:
            k,v=line.split(' = ',1);flags[k]=shlex.split(v.replace(W,SOURCE))
    obj=P/'capacity_probe.o';binary=P/'capacity_probe'
    run('compile-capacity-probe',['/usr/bin/c++',*flags['CXX_DEFINES'],*flags['CXX_INCLUDES'],
        *flags['CXX_FLAGS'],'-c',str(P/'capacity_probe.cpp'),'-o',str(obj)])
    link=shlex.split((B/'CMakeFiles/test_memtable_slot_storage.dir/link.txt').read_text())
    link=[a for a in link if not a.startswith(('-Wl,--wrap=', '-Wl,--dependency-file='))]
    link=[str(obj) if a.endswith('test_memtable_slot_storage.cpp.o') else a for a in link]
    link[link.index('-o')+1]=str(binary)
    run('link-capacity-probe',link)
    model=derive()
    cases={name+'-'+kind:model[name][kind] for name in ('minimum','initial') for kind in ('current','restored')}
    cases['minimum-restored-32-shards']=capacity(model['minimum']['restored']['grant_bytes'],32,True)
    for name,c in cases.items():
        run(name,[str(binary),str(c['logical_bytes_per_shard']),str(c['resident_limit_per_shard']),
            str(c['records_per_shard']),str(c['charged_bytes'])])
    state.update(state='PASS', model=model, engine_binary=build['binaries'], core_library=build['cores'])
    save()
except BaseException as error:
    state.update(state='FAILED', error=repr(error));save();raise
