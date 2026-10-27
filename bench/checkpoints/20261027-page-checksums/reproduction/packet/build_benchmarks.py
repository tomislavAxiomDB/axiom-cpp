from pathlib import Path
import datetime, fcntl, hashlib, json, os, shutil, subprocess, time

P = Path(__file__).resolve().parent
R = Path('/mnt/nvme1/axiom-pressure-service.20261020')
W = Path('/home/ubuntu/axiom-pressure-service')
SCRATCH = Path('/mnt/nvme1/axiom-page-checksums.20261027')
OUT = P / 'bin'
OLD_OUT = Path('/mnt/ebs-archive/axiom-cache-dropless-v37-bin')
OLD_W = Path('/home/ubuntu/axiom-pressure-service')
state = {'state': 'RUNNING', 'pid': os.getpid(), 'steps': []}
def read(path): return json.loads(Path(path).read_text())
def digest(path): return hashlib.sha256(Path(path).read_bytes()).hexdigest()
def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    tmp = P / 'benchmark-build.tmp'; tmp.write_text(json.dumps(state, indent=2) + '\n')
    tmp.replace(P / 'benchmark-build.json')
def run(name, args, cwd=W, extra=None):
    state['current'] = name; save(); start = time.monotonic()
    args = list(map(str, args))
    with (P / (name + '.log')).open('w') as out:
        result = subprocess.run(args, cwd=cwd, env=os.environ | {'TMPDIR': str(SCRATCH/'tmp')} | (extra or {}), stdout=out, stderr=subprocess.STDOUT)
    state['steps'].append({'name':name,'argv':args,'cwd':str(cwd),'returncode':result.returncode,'seconds':time.monotonic()-start}); save()
    if result.returncode: raise RuntimeError(name + ' failed')
def check_source():
    for name, expected in read(P/'candidate-manifest.json')['files'].items():
        assert digest(W/name) == expected, name
with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        qualification = read(P/'qualification-status.json')
        assert qualification['state'] == 'PASS' and all(s['returncode']==0 for s in qualification['steps'])
        assert subprocess.run(['pgrep','-x','ycsb'],stdout=subprocess.DEVNULL).returncode==1
        check_source(); OUT.mkdir(exist_ok=True)
        prior_path = R/'cache-dropless-v37/benchmark-build.json'; prior=read(prior_path)
        assert prior['state']=='PASS'
        state['ycsb_recipe']={'path':str(prior_path),'sha256':digest(prior_path)}
        for step in prior['steps']:
            args=[a.replace(str(OLD_W),str(W)).replace(str(OLD_OUT),str(OUT)).replace('/mnt/ebs-archive/axiom-durability-build/libaxiom_core.a',str(SCRATCH/'build-release/libaxiom_core.a')) for a in step['argv']]
            run(step['name'],args,R/'ycsb-v16' if step['name']=='link-ycsb' else W)
        build=SCRATCH/'build-workloads'
        args=['cmake','-S',W/'bench/workloads','-B',build,'-DCMAKE_BUILD_TYPE=Release','-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10','-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF','-DAXIOM_USE_JEMALLOC=OFF','-DAXIOM_WORKLOADS_ROCKSDB=ON','-DRocksDB_DIR=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install/lib/cmake/rocksdb']
        for dependency in ('abseil','nlohmann_json','xxhash','zstd'):
            args.append('-DFETCHCONTENT_SOURCE_DIR_'+dependency.upper()+'=/home/ubuntu/axiom-cpp/build/_deps/'+dependency+'-src')
        run('configure-native',args)
        for relative in ('engine/CMakeFiles/axiom_core.dir/flags.make','CMakeFiles/axiom-relational-mixed.dir/flags.make'):
            expected=Path('/mnt/ebs-archive/axiom-durability-workload',relative).read_text().replace(str(OLD_W),str(W))
            assert (build/relative).read_text()==expected, 'native compile profile drift: '+relative
        run('build-native',['cmake','--build',build,'-j4','--target','axiom-relational-mixed'])
        native=OUT/'axiom-relational-mixed'; shutil.copy2(build/'axiom-relational-mixed',native)
        checks=P/'native-driver-check'; checks.mkdir()
        argv=next(item['argv'] for item in read(R/'durability-driver-checks/results.json') if item['name']=='axiom-sync').copy()
        argv[0]=str(native); argv[argv.index('--db')+1]=str(checks/'db')
        clean={k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD','MALLOC_CONF','MALLOC_ARENA_MAX')}
        with (checks/'diagnostic.jsonl').open('w') as output,(checks/'stderr.log').open('w') as error:
            result=subprocess.run(argv,cwd=W,env=clean,stdout=output,stderr=error)
        (checks/'result.json').write_text(json.dumps({'argv':argv,'returncode':result.returncode,'scope':'Inherited 1185-entry synchronous correctness fixture, separate from representative settings'},indent=2)+'\n')
        assert result.returncode==0,'native driver failed'
        run('validate-native-driver',['python3',W/'bench/workloads/validate_relational_mixed.py',checks/'diagnostic.jsonl','--durable-transactions'])
        check_source()
        state.update(state='PASS',source_manifest=str(P/'candidate-manifest.json'),source_manifest_sha256=digest(P/'candidate-manifest.json'),qualification=str(P/'qualification-status.json'),qualification_sha256=digest(P/'qualification-status.json'),binaries={str(OUT/name):digest(OUT/name) for name in ('ycsb','axiom-relational-mixed')},cores={str(path):digest(path) for path in (SCRATCH/'build-release/libaxiom_core.a',build/'engine/libaxiom_core.a')})
        save(); print('PASS benchmark builds and native driver check')
    except BaseException as error:
        state.update(state='FAILED',error=repr(error));save();raise
