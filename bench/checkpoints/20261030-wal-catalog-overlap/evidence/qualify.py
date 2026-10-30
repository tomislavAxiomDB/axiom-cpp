import datetime, fcntl, hashlib, json, os, subprocess
from pathlib import Path

out = Path(__file__).resolve().parent
repo = Path('/home/ubuntu/axiom-relational-layer')
source = out / 'source'
scratch = Path('/mnt/nvme1') / out.name
state = {'state': 'RUNNING', 'pid': os.getpid(),
         'start_ticks': int(Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19]),
         'invocation_id': os.environ.get('INVOCATION_ID'), 'steps': []}
def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (out / 'qualification-status.json').write_text(json.dumps(state, indent=2) + '\n')
def run(name, argv):
    step = {'name': name, 'argv': list(map(str, argv))}
    state['phase'] = name; state['steps'].append(step); save()
    with (out / (name + '.log')).open('w') as log:
        child = subprocess.Popen(step['argv'], stdout=log, stderr=subprocess.STDOUT)
        step['pid'] = child.pid; save(); step['returncode'] = child.wait()
    save()
    if step['returncode']: raise RuntimeError(name + ' failed')
def check_source():
    manifest = json.loads((out / 'source-manifest.json').read_text())
    for name, expected in manifest.items():
        assert hashlib.sha256((source / name).read_bytes()).hexdigest() == expected, name
        if name.startswith(('src/', 'include/', 'tests/')) or name == 'CMakeLists.txt':
            current = repo / name
            if current.is_file(): assert hashlib.sha256(current.read_bytes()).hexdigest() == expected, name
def configure(name, root, build, flags='', debug=False):
    args = json.loads(Path('/mnt/ebs-archive/axiom-relational-layer.20261027/configure-performance-1.json').read_text())['argv']
    args[args.index('-S') + 1] = str(root); args[args.index('-B') + 1] = str(build)
    if root.name != 'relational':
        args += ['-DBUILD_TESTING=ON', '-DAXIOM_BUILD_RELATIONAL_COMPARISON=ON',
                 '-DCMAKE_CXX_FLAGS=-DAXIOM_INSTRUMENT=0' + (' ' + flags if flags else '')]
    args += ['-DCMAKE_EXE_LINKER_FLAGS=' + ('-fsanitize=address,undefined' if debug else '')]
    if debug: args += ['-DCMAKE_BUILD_TYPE=Debug']
    run(name, args)
def build_and_test(name, build, targets, regex, jobs=8):
    run(name + '-compile', ['cmake', '--build', build, '-j' + str(jobs), '--target', *targets])
    run(name + '-test', ['ctest', '--test-dir', build, '--output-on-failure', '--stop-on-failure', '-R', regex])

try:
    assert os.environ.get('MALLOC_ARENA_MAX') == '16'
    lock = open('/mnt/nvme1/.axiom-benchmark.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    check_source()
    build = scratch / 'build-release'
    configure('release-configure', source, build)
    build_and_test('focused', build, ['test_storage_append_sync', 'test_storage_pool', 'test_wal_durability'], '^(storage_append_sync|storage_pool|wal_durability)$')
    targets = ['test_storage_append_sync', 'test_storage_pool', 'test_database_pool', 'test_wal_serialization', 'test_wal_write_pipeline',
               'test_wal_async_sync', 'test_wal_pipeline_handoff', 'test_wal_durability',
               'test_wal_flush_coverage', 'test_wal_tail_recovery', 'test_wal_replay_order',
               'test_database_io_close', 'test_transactions', 'test_transaction_multiget', 'test_relational_layer', 'test_database_merge', 'test_ttl',
               'test_shared_pipeline_cache', 'test_owned_batch_publication']
    regex = '^(storage_append_sync|storage_pool|database_pool.*|rolling_bottom_pool|wal_serialization.*|wal_write_pipeline|wal_async_sync.*|wal_pipeline_handoff|wal_durability|wal_flush_coverage|wal_tail_recovery|wal_replay_order|database_io_close.*|database_close_compaction.*|transactions.*|transaction_multiget.*|database_merge.*|ttl.*|relational_layer.*|shared_pipeline_cache.*|owned_batch_publication)$'
    build_and_test('release', build, targets, regex)
    check_source()
    build = scratch / 'build-sanitizer'
    configure('sanitizer-configure', source, build, '-fsanitize=address,undefined -fno-sanitize-recover=all', True)
    build_and_test('sanitizer', build, ['test_storage_append_sync', 'test_transaction_write_set', 'test_transaction_lock_manager', 'test_transaction_multiget', 'test_database_merge', 'test_ttl', 'test_storage_pool', 'test_database_pool', 'test_wal_write_pipeline', 'test_wal_durability', 'test_wal_serialization', 'test_wal_async_sync', 'test_transactions', 'test_relational_layer'],
                   '^(storage_append_sync|transaction_write_set|transaction_lock_manager|transaction_multiget|database_merge|ttl|storage_pool|database_pool|wal_write_pipeline|wal_durability|wal_serialization_pool|wal_async_sync_pool|transactions_wal|relational_layer)$', 4)
    check_source()
    build = scratch / 'build-performance'
    configure('performance-configure', source / 'bench/relational', build)
    run('performance-compile', ['cmake', '--build', build, '-j8', '--target', 'order_comparison', 'test_relational_layer'])
    for streaming in (False, True):
        if streaming: os.environ['AXIOM_ROUTE_STREAMING'] = '1'
        else: os.environ.pop('AXIOM_ROUTE_STREAMING', None)
        for wal in (True, False):
            run('performance-test-' + ('streaming-' if streaming else '') + ('wal' if wal else 'nowal'),
                [build / 'test_relational_layer'] + ([] if wal else ['--wal-off']))
    os.environ.pop('AXIOM_ROUTE_STREAMING', None)
    check_source(); state['state'] = 'PASS'
except BaseException as error:
    state['state'] = 'FAIL'; state['error'] = str(error); raise
finally: save()
