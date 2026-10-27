import datetime, hashlib, json, os, re, subprocess, sys, time
from pathlib import Path
P=Path('/mnt/ebs-archive/axiom-page-checksums.20261027')
S=Path('/mnt/nvme1/axiom-page-checksums.20261027')
W=Path('/home/ubuntu/axiom-pressure-service')
manifest_path=P/'candidate-manifest.json'
manifest=json.loads(manifest_path.read_text())
def verify_source():
    for name,sha in manifest['files'].items():
        assert hashlib.sha256((W/name).read_bytes()).hexdigest()==sha,'working source drift: '+name
        assert hashlib.sha256((Path(manifest['snapshot'])/name).read_bytes()).hexdigest()==sha,'frozen source drift: '+name
verify_source()
mode=sys.argv[1]
assert mode in ['release','sanitizer']
B=S/('build-'+mode)
state={'state':'RUNNING','mode':mode,'pid':os.getpid(),'steps':[],'source_manifest_sha256':hashlib.sha256(manifest_path.read_bytes()).hexdigest()}
status_path=P/('qualification-'+mode+'.json')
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
selected=set(json.loads(Path('/mnt/ebs-archive/axiom-refresh-delete.20261027/qualification-status.json').read_text())['selected_tests'])
for feature in ['column_families','transactions','transaction_multiget','database_merge','ttl','compaction_filter','manual_compaction','backup']:
    for suffix in ['', '_streaming', '_wal', '_wal_streaming']: selected.add(feature+suffix)
selected.update(['wal_tail_recovery','wal_replay_order','wal_durability','wal_flush_coverage','column_family_drop_wal','column_family_drop_wal_streaming','database_governor_shutdown','pool_database_namespaces','pool_database_namespaces_streaming','options_file','ingest','ingest_streaming'])
selected.update(['page_checksums','database_page_corruption','database_page_corruption_streaming','page_aligned_format','flush_range_writer','file_number_allocator','sorted_run_reader_seek','sorted_run_reader_view','flush_version_groups','bucket_metadata_read_extent','bucket_metadata_heap_accounting','range_tombstone_metadata','checkpoint','checkpoint_streaming','scan_session','flush_metadata_commit','parallel_flush_metadata_commit','typed_flush_metadata_commit','typed_parallel_flush_metadata_commit'])
assert not selected.intersection({'database_nowal_rotation','fuzzer','zstreamtest'})
listing=json.loads(subprocess.check_output(['ctest','--show-only=json-v1'],cwd=B,text=True))
tests={t['name']:t for t in listing['tests']}
assert not selected-tests.keys(),selected-tests.keys()
commands={name:Path(path).name for name,path in re.findall(r'add_test\((\S+) \"([^\"]+)\"', (B/'CTestTestfile.cmake').read_text())}
assert not selected-commands.keys(),selected-commands.keys()
targets=sorted({commands[name] for name in selected})
state['selected_tests']=sorted(selected);state['targets']=targets;save()
run('build',['cmake','--build',str(B),'-j8','--target',*targets])
regex='^('+'|'.join(re.escape(x) for x in sorted(selected))+')$'
run('tests',['ctest','--output-on-failure','-j4','-R',regex],cwd=B)
verify_source()
state['state']='PASS';save()
