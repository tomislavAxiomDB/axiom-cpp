import datetime, json, os, subprocess, sys, time
from pathlib import Path
P=Path('/mnt/ebs-archive/axiom-durability-hardening.20261027')
S=Path('/mnt/nvme1/axiom-durability-hardening.20261027')
W=Path('/home/ubuntu/axiom-pressure-service')
B=S/'build-release'
state={'state':'RUNNING','pid':os.getpid(),'steps':[]}
def save():
    state['utc']=datetime.datetime.now(datetime.timezone.utc).isoformat()
    (P/'baseline-status.json').write_text(json.dumps(state,indent=2)+'\n')
def run(name,args,cwd=W,expected=(0,)):
    state['current']=name;save();started=time.monotonic()
    with (P/(name+'.log')).open('w') as out:
        result=subprocess.run(args,cwd=cwd,stdout=out,stderr=subprocess.STDOUT,env={**os.environ,'TMPDIR':str(S/'baseline-fixtures')})
    step={'name':name,'argv':args,'returncode':result.returncode,'seconds':time.monotonic()-started}
    state['steps'].append(step);save();print(json.dumps(step),flush=True)
    if result.returncode not in expected:
        state['state']='FAILED';save();sys.exit(1)
(S/'baseline-fixtures').mkdir(exist_ok=True)
active=subprocess.run(['pgrep','-a','-f',r'(^|/)(ycsb|axiom-relational-mixed|test_wal_tail_recovery|test_column_families)( |$)'],capture_output=True,text=True)
if active.returncode!=1: raise RuntimeError('Active conflicting process: '+active.stdout)
run('baseline-configure',['cmake','-S',str(W),'-B',str(B),'-DCMAKE_BUILD_TYPE=Release','-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10','-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF','-DAXIOM_USE_JEMALLOC=OFF','-DCMAKE_EXPORT_COMPILE_COMMANDS=ON','-DFETCHCONTENT_SOURCE_DIR_ABSEIL=/home/ubuntu/axiom-cpp/build/_deps/abseil-src','-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=/home/ubuntu/axiom-cpp/build/_deps/nlohmann_json-src','-DFETCHCONTENT_SOURCE_DIR_XXHASH=/home/ubuntu/axiom-cpp/build/_deps/xxhash-src','-DFETCHCONTENT_SOURCE_DIR_ZSTD=/home/ubuntu/axiom-cpp/build/_deps/zstd-src'])
run('baseline-build',['cmake','--build',str(B),'-j8','--target','test_wal_tail_recovery','test_column_families','test_wal_replay_order'])
run('baseline-regressions',['ctest','--output-on-failure','-R','^(wal_tail_recovery|column_families_wal|wal_replay_order)$'],cwd=B,expected=(8,))
state['state']='EXPECTED_FAILURE_CAPTURED';save()
