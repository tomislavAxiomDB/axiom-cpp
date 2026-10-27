import datetime, json, os, re, subprocess, sys, time
from pathlib import Path
P=Path('/mnt/ebs-archive/axiom-page-checksums.20261027')
S=Path('/mnt/nvme1/axiom-page-checksums.20261027')
W=Path('/home/ubuntu/axiom-pressure-service')
mode=sys.argv[1]
assert mode in ['release','sanitizer']
B=S/('build-'+mode)
state={'state':'RUNNING','mode':mode,'pid':os.getpid(),'steps':[]}
status_path=P/('core-'+mode+'.json')
def save():
    state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
    status_path.write_text(json.dumps(state,indent=2)+'\n')
def run(name,args,cwd=W):
    state['current']=name;save();started=time.monotonic()
    with (P/(mode+'-'+name+'.log')).open('w') as out:
        result=subprocess.run(args,cwd=cwd,stdout=out,stderr=subprocess.STDOUT,env={**os.environ,'TMPDIR':str(S/(mode+'-fixtures'))})
    step={'name':name,'argv':args,'returncode':result.returncode,'seconds':time.monotonic()-started}
    state['steps'].append(step);save();print(json.dumps(step),flush=True)
    if result.returncode:
        state['state']='FAILED';save();sys.exit(result.returncode)
(S/(mode+'-fixtures')).mkdir(exist_ok=True)
active=subprocess.run(['pgrep','-a','-f',r'(^|/)(ycsb|axiom-relational-mixed|test_wal_tail_recovery|test_column_families)( |$)'],capture_output=True,text=True)
if active.returncode!=1: raise RuntimeError('Active conflicting process: '+active.stdout)
config=['cmake','-S',str(W),'-B',str(B),'-DCMAKE_BUILD_TYPE='+('Release' if mode=='release' else 'Debug'),'-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10','-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF','-DAXIOM_USE_JEMALLOC=OFF','-DCMAKE_EXPORT_COMPILE_COMMANDS=ON','-DFETCHCONTENT_SOURCE_DIR_ABSEIL=/home/ubuntu/axiom-cpp/build/_deps/abseil-src','-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=/home/ubuntu/axiom-cpp/build/_deps/nlohmann_json-src','-DFETCHCONTENT_SOURCE_DIR_XXHASH=/home/ubuntu/axiom-cpp/build/_deps/xxhash-src','-DFETCHCONTENT_SOURCE_DIR_ZSTD=/home/ubuntu/axiom-cpp/build/_deps/zstd-src']
if mode=='sanitizer': config+=['-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all','-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined']
run('configure',config)
cache=(B/'CMakeCache.txt').read_text()
for expected in ['AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2:STRING=10','AXIOM_TRLMAP_MALLOC_ENTRIES:BOOL=OFF','AXIOM_USE_JEMALLOC:BOOL=OFF']:
    assert expected in cache,expected
run('build-core',['cmake','--build',str(B),'-j8','--target','axiom_core'])
state['state']='CORE_BUILT';save()
