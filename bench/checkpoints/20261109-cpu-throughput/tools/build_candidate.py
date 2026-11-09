from pathlib import Path
import json, os, shutil, subprocess

record = Path('/home/ubuntu/axiom-cpu-repair-20261109')
r = Path('/tmp/axiom-cpu-repair-20261109')
repo = Path('/home/ubuntu/axiom-relational-layer')
q = '/mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-v1'
inputs = r / 'inputs'
out = r / 'candidate'
out.mkdir(exist_ok=True)
logs = record / 'candidate-build'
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
run('heap-build', [*flags,str(repo/'tests/test_scan_merge_heap.cpp'),'-o',str(out/'test_scan_merge_heap')])
run('heap-test', [str(out/'test_scan_merge_heap')])
shutil.copy2(libs[0],out/'libaxiom_core.a')
for name in ['compaction','database_scan']:
    shutil.copy2(repo/('src/'+name+'.cpp'),out/(name+'.cpp'))
    run(name+'-build', [*flags,'-c',str(out/(name+'.cpp')),'-o',str(out/(name+'.cpp.o'))])
    run(name+'-archive', ['ar','r',str(out/'libaxiom_core.a'),str(out/(name+'.cpp.o'))])
libs[0] = str(out/'libaxiom_core.a')
tests = [('test_compaction_route_pipeline', []), ('test_scan_session', []),
         ('test_database_scan_bounds', []), ('test_scan_empty_owner_release',['-Wl,--wrap=pread']),
         ('test_scan_buffer_fill',['-Wl,--wrap=io_uring_submit']),
         ('test_flush_version_groups',[]), ('test_database_scan',[])]
for name,extra in tests:
    run(name+'-build', [*flags,str(repo/('tests/'+name+'.cpp')),*libs,*extra,'-o',str(out/name)])
    run(name,[str(out/name)])
for arg in ['--check-scan-limit','--check-scan-coverage','--check-compacted-deletion-coverage',
            '--check-seal-scan-coverage','--check-scan-unpublished-gap','--check-scan-gap-continuation']:
    run(arg[2:],[str(out/'test_database_scan'),arg])
new_link = [remap(a) for a in link]
new_link[new_link.index('-o')+1] = str(out/'ycsb')
new_link[new_link.index(str(inputs)+q+'/libaxiom_core.a')] = str(out/'libaxiom_core.a')
run('ycsb-link',new_link)
(logs/'PASS').write_text('Correctness gates passed. CPU/throughput improvement remains unverified.\n')
