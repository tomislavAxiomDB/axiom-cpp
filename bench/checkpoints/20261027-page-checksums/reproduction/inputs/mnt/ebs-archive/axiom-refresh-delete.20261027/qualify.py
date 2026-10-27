from pathlib import Path
import datetime, fcntl, hashlib, json, os, re, subprocess, time

P = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-refresh-delete')
SCRATCH = Path('/mnt/nvme1/axiom-refresh-delete.20261027')
SELECT = re.compile(r'^(trl_.*|stable_refresh_mutation_provenance|database_delete|database_range_.*|manual_compaction.*|compaction_filter.*|compaction_versions|transactions.*|transaction_multiget.*|replay_batch|checkpoint.*|bottom_epoch_crash_recovery|streaming_route.*crash_recovery|rolling_.*crash_recovery|database_io_close_compaction.*|database_close_compaction.*)$')
state = {'state': 'RUNNING', 'pid': os.getpid(), 'steps': []}
SCRATCH.mkdir(exist_ok=True)
(SCRATCH / 'tmp').mkdir(exist_ok=True)
env = os.environ.copy() | {'TMPDIR': str(SCRATCH / 'tmp'), 'AXIOM_IO_SCHED_MODE': 'pressure'}
def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    tmp = P / 'qualification-status.tmp'
    tmp.write_text(json.dumps(state, indent=2) + '\n')
    tmp.replace(P / 'qualification-status.json')
def run(name, args, cwd=W, extra=None):
    state['current'] = name; save(); start = time.monotonic()
    args = list(map(str, args))
    with (P / (name + '.log')).open('w') as out:
        result = subprocess.run(args, cwd=cwd, env=env | (extra or {}), stdout=out, stderr=subprocess.STDOUT)
    state['steps'].append({'name': name, 'argv': args, 'returncode': result.returncode, 'seconds': time.monotonic() - start})
    save()
    if result.returncode: raise RuntimeError(name + ' failed; see retained log')
def source_manifest():
    names = subprocess.check_output(['git','ls-files','--cached','--others','--exclude-standard','-z'], cwd=W).decode().split('\0')
    return {name: hashlib.sha256((W / name).read_bytes()).hexdigest() for name in sorted(set(names)) if (name == 'CMakeLists.txt' or name.startswith(('src/','include/','tests/','lib/','third_party/','bench/workloads/'))) and (W / name).is_file()}
with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        assert subprocess.run(['pgrep','-x','ycsb'], stdout=subprocess.DEVNULL).returncode == 1
        frozen = source_manifest()
        (P / 'candidate-manifest.json').write_text(json.dumps({'source': str(W), 'files': frozen}, indent=2) + '\n')
        run('diff-check', ['git','diff','--check'])
        for label, config in [('release','Release'), ('sanitizer','Debug')]:
            build = SCRATCH / ('build-' + label)
            args = ['cmake','-S',W,'-B',build,'-DCMAKE_BUILD_TYPE=' + config,'-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10','-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF','-DAXIOM_USE_JEMALLOC=OFF']
            for dependency in ('abseil','nlohmann_json','xxhash','zstd'):
                args.append('-DFETCHCONTENT_SOURCE_DIR_' + dependency.upper() + '=/home/ubuntu/axiom-cpp/build/_deps/' + dependency + '-src')
            if label == 'sanitizer':
                args += ['-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all','-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined']
            run('configure-' + label, args)
            extra = {} if label == 'release' else {'ASAN_OPTIONS':'detect_leaks=1:abort_on_error=1','UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1'}
            run('build-directed-' + label, ['cmake','--build',build,'-j8','--target','test_stable_refresh_mutation_provenance'])
            run('directed-' + label, ['ctest','--output-on-failure','-R','^stable_refresh_mutation_provenance$'], build, extra)
            catalog = json.loads(subprocess.check_output(['ctest','--show-only=json-v1'], cwd=build, text=True))
            names = sorted(t['name'] for t in catalog['tests'] if SELECT.match(t['name']))
            assert len(names) >= 40 and not any(x in name for name in names for x in ('database_nowal_rotation','fuzzer','zstreamtest'))
            commands = dict(re.findall(r'add_test\(\s*NAME\s+(\S+)\s+COMMAND\s+([^\s)]+)', (W/'CMakeLists.txt').read_text()))
            targets = sorted({commands[name] for name in names})
            state['selected_tests'] = names; state['targets'] = targets; save()
            run('build-gates-' + label, ['cmake','--build',build,'-j8','--target',*targets])
            # The directed test already passed against this exact binary.
            regex = '^(' + '|'.join(re.escape(name) for name in names if name != 'stable_refresh_mutation_provenance') + ')$'
            run('gates-' + label, ['ctest','--output-on-failure','-j4','-R',regex], build, extra)
            assert source_manifest() == frozen, 'candidate source drifted during qualification'
        state['state'] = 'PASS'; save()
        print('PASS release and sanitizer qualification')
    except BaseException as error:
        state.update(state='FAILED', error=repr(error)); save(); raise
