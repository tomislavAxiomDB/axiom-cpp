from pathlib import Path
import json, os, shutil, subprocess, sys

record = Path('/home/ubuntu/axiom-cpu-repair-20261109')
r = Path('/tmp/axiom-cpu-repair-20261109')
repo = Path('/home/ubuntu/axiom-relational-layer')
q = '/mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-v1'
inputs = r / 'inputs'
out = r / 'route-candidate'
out.mkdir(exist_ok=True)
logs = record / 'route-build'
logs.mkdir(exist_ok=True)
shutil.copy2(repo/'include/scan_merge_heap.h', out/'scan_merge_heap.h')
def remap(a):
    if a.startswith('-I'): return '-I' + str(inputs) + a[2:]
    if a.startswith('/') and not a.startswith('/usr/'): return str(inputs) + a
    return a
cc = json.loads((record/'compile-baseline.json').read_text())
flags = [remap(a) for a in cc[:cc.index('-c')]]
flags.insert(1, '-I' + str(out))
link = json.loads((record/'link-baseline.json').read_text())
libs = [remap(a) for a in link[link.index(q + '/libaxiom_core.a'):]]
env = dict(os.environ, TMPDIR=str(out), MALLOC_ARENA_MAX='16')
def run(name, cmd, timeout=300):
    (logs/(name+'.command.json')).write_text(json.dumps(cmd,indent=2)+'\n')
    with (logs/(name+'.log')).open('w') as f:
        done = subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,env=env,timeout=timeout)
    print(name, 'exit', done.returncode, flush=True)
    if done.returncode:
        print((logs/(name+'.log')).read_text()[-6000:],flush=True)
        raise RuntimeError(name)

oldlibs=libs.copy()
libs[0]=str(out/'libaxiom_core.a')
if '--resume' not in sys.argv:
    shutil.copy2(repo/'include/trl_map.h',out/'trl_map.h')
    run('trl-build', [*flags,'-c',str(repo/'src/trl_map.cpp'),'-o',str(out/'trl_map.cpp.o')],timeout=600)
    shutil.copy2(r/'candidate/libaxiom_core.a',out/'libaxiom_core.a')
    run('trl-archive',['ar','r',str(out/'libaxiom_core.a'),str(out/'trl_map.cpp.o')])
    for name in ['test_trl_route_projection','test_trl_packed_retire','test_trl_lazy_widen']:
        run(name+'-build',[*flags,str(repo/('tests/'+name+'.cpp')),*libs,'-o',str(out/name)])
        run(name,[str(out/name)],timeout=300)
run('route-baseline-build',[*flags,str(repo/'tests/test_trl_route_projection.cpp'),*oldlibs,'-o',str(out/'route-baseline')])
run('route-baseline-cpu',[str(out/'route-baseline'),'--benchmark'])
run('route-candidate-cpu',[str(out/'test_trl_route_projection'),'--benchmark'])
new_link=[remap(a) for a in link]
new_link[new_link.index('-o')+1]=str(out/'ycsb')
new_link[new_link.index(str(inputs)+q+'/libaxiom_core.a')]=str(out/'libaxiom_core.a')
run('ycsb-link',new_link)
(logs/'PASS').write_text('Routing gates passed; representative end-to-end CPU/throughput improvement remains unverified.\n')
