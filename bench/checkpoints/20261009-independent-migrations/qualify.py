#!/usr/bin/env python3
"""Qualify independent migration invariants; never launch a representative DB."""

import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


LOCK = Path('/mnt/nvme1/.axiom-benchmark.lock')
DEPENDENCIES = Path('/home/ubuntu/axiom-cpp/build/_deps')
BUILD_OPTIONS = {
    'AXIOM_TRLMAP_MALLOC_ENTRIES': 'OFF',
    'AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2': '10',
    'AXIOM_USE_JEMALLOC': 'OFF',
    'BUILD_TESTING': 'ON',
}
FOCUS = [
    'trl_staging_independence', 'staging_migration_progress',
    'trl_migration_concurrency', 'trl_lazy_widen', 'trl_lazy_narrow',
    'trl_flush_lazy_batch', 'trl_packed_retire', 'trl_packed_retire_no_shrink',
    'trl_inplace_insert', 'trl_reachable_incoming', 'trl_empty_level_birth',
    'compaction_admission',
]
CORE = FOCUS + [
    'owned_batch_publication', 'ingest', 'ingest_streaming', 'checkpoint',
    'checkpoint_streaming', 'trl_governor_freeze', 'trl_fresh_incoming',
    'trl_reachable_database', 'trl_flush_packed', 'trl_value_visibility',
    'trl_memory_accounting', 'trl_min_known_bits', 'trl_memory_geometry',
    'uring_group_completion', 'uring_group_completion_fallback', 'uring_overlap',
    'uring_overlap_fallback', 'uring_eintr', 'write_sequence_domain', 'page_cache',
    'shared_page_cache', 'shared_pipeline_cache', 'shared_pipeline_cache_coflush',
    'shared_pipeline_cache_fused', 'shared_pipeline_cache_retain', 'fence_restart',
    'byte_key_order', 'bucket_metadata_read_extent', 'transaction_lock_manager',
    'database_batch', 'database_batch_keyshard', 'database_batch_coalesced',
    'database_batch_fused', 'database_write_stalls', 'database_write_stalls_coalesced',
    'database_write_stalls_fused', 'transactions', 'transactions_streaming',
    'transaction_multiget', 'transaction_multiget_streaming', 'database_snapshots',
    'database_snapshots_streaming', 'snapshot_mutation_gate', 'memtable_history_budget',
    'database_merge', 'database_merge_streaming', 'column_families',
    'column_families_streaming', 'ttl', 'ttl_streaming', 'database_scan_bounds',
    'database_range_delete', 'database_range_delete_coalesced',
    'database_range_delete_fused', 'database_range_empty_cohorts', 'database_delete',
    'database_range_reclamation', 'memtable_budget', 'memtable_shard_leases',
    'replay_bound_bottom', 'run_generation',
    'bottom_epoch_crash_recovery', 'streaming_route_finish_crash_recovery',
    'rolling_finish_crash_recovery',
]
SANITIZED = FOCUS + [
    'trl_memory_accounting', 'owned_batch_publication', 'write_sequence_domain',
    'database_snapshots',
]


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def sources(source):
    files = {source / 'CMakeLists.txt', source / 'lib/rinne/CMakeLists.txt'}
    files.update((source / 'bench/checkpoints/20261009-independent-migrations').glob('*.py'))
    for directory, patterns in (
        ('include', ('**/*.h',)), ('src', ('*.cpp',)), ('tests', ('*.cpp',)),
        ('lib/rinne', ('**/*.h', '**/*.cpp')),
        ('bench/workloads', ('*.h', '*.cpp', '*.py', '*.json', 'CMakeLists.txt')),
    ):
        for pattern in patterns:
            files.update((source / directory).glob(pattern))
    return {str(p.relative_to(source)): digest(p) for p in sorted(files)}


def qualify_workload(source, root, stage, state, run):
    """Exercise changed engine with bounded models and untouched production preflight."""
    for prerequisite in ('core', 'sanitizer'):
        prior = root / prerequisite
        if json.loads((prior / 'status.json').read_text())['state'] != 'PASS':
            raise RuntimeError(prerequisite + ' qualification missing')
        if json.loads((prior / 'sources.json').read_text()) != sources(source):
            raise RuntimeError('source changed after ' + prerequisite)
    sys.path.insert(0, str(source / 'bench/workloads'))
    from snapshot_profile import environment, preflight
    from validate_relational_mixed import validate

    build = root / 'workload-build'
    configure = ['cmake', '-S', str(source / 'bench/workloads'), '-B', str(build),
                 '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                 '-DAXIOM_WORKLOADS_ROCKSDB=ON', '-DAXIOM_USE_JEMALLOC=OFF',
                 '-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF',
                 '-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10',
                 '-DRocksDB_DIR=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install/lib/cmake/rocksdb']
    configure += ['-DFETCHCONTENT_SOURCE_DIR_' + name.upper() + '=' +
                  str(DEPENDENCIES / (name + '-src'))
                  for name in ('xxhash', 'abseil', 'zstd', 'nlohmann_json')]
    targets = ['axiom-relational-mixed', 'axiom-relational-mixed-diagnostic',
               'axiom-test-relational', 'rocksdb-relational-mixed', 'rocksdb-test-relational']
    run('configure', configure)
    run('build', ['cmake', '--build', str(build), '--target'] + targets + ['--parallel', '8'])
    shared_profile = json.loads((source / 'bench/workloads/relational_mixed_profile.json').read_text())
    for engine in ('axiom', 'rocksdb'):
        run(engine + '-relational-model', [str(build / (engine + '-test-relational'))])
        binary = build / (engine + '-relational-mixed')
        for name, warm in (('counted', 0), ('timed-warmup', 2), ('stock-window-20', 0),
                           ('explicit-pool', 0), ('96-callers', 0)):
            profile = dict(shared_profile, warmup_seconds=warm, measurement_seconds=0)
            if name not in ('explicit-pool', '96-callers'):
                profile.pop('transaction_callers')
            elif name == 'explicit-pool':
                profile['transaction_callers'] = 5
            if warm:
                profile['weights'] = {'new-order': 1, 'payment': 1, 'order-status': 48,
                                      'delivery': 1, 'stock-level': 49}
            profile_path = stage / (name + '-profile.json')
            profile_path.write_text(json.dumps(profile, indent=2) + '\n')
            label = engine + '-' + name
            cmd = [str(binary), '--db', str(stage / label), '--profile', 'correctness-fixture',
                   '--mixed-profile', str(profile_path), '--warehouses', '2', '--districts', '2',
                   '--customers', '7', '--items', '17', '--orders', '7', '--lines', '5',
                   '--stock-window', '2', '--stock-threshold', '96', '--writers', '3',
                   '--readers', '3', '--seconds', '0', '--queries', '1001',
                   '--value-bytes', '128', '--validation-keys', '0']
            if name == 'stock-window-20':
                for flag, value in (('customers', '40'), ('items', '1000'), ('orders', '40'),
                                    ('lines', '10'), ('stock-window', '20'), ('stock-threshold', '20')):
                    cmd[cmd.index('--' + flag) + 1] = value
            if name in ('explicit-pool', '96-callers'):
                cmd[cmd.index('--warehouses') + 1] = str(profile['transaction_callers'])
            run(label, cmd, json_output=True)
            rows = [json.loads(line) for line in (stage / (label + '.jsonl')).read_text().splitlines()]
            result = validate(stage / (label + '.jsonl'))
            (stage / (label + '-validation.json')).write_text(json.dumps(result, indent=2) + '\n')
            callers = profile.get('transaction_callers', 3)
            if (rows[0]['point_read_execution'] != 'independent-point-and-update-batches-v2' or
                    rows[0]['transaction_callers'] != callers or rows[0]['writers'] != 3):
                raise RuntimeError('fixture caller/point-execution mismatch')
            if any(row['callers'] != callers or len(row['caller_attempts']) != callers
                   for row in rows if row['event'] == 'phase' and row['phase'].startswith('mixed-')):
                raise RuntimeError('fixture caller accounting mismatch')
        dimensions = json.loads((source / 'bench/workloads/semantic_workloads.json').read_text())['relational-mixed']
        unopened = stage / (engine + '-never-created')
        cmd = [str(binary), '--db', str(unopened), '--profile', 'validated-production-v1',
               '--profile-lock', str(source / 'bench/workloads/snapshot_production_profile.json'),
               '--mixed-profile', str(source / 'bench/workloads/relational_mixed_profile.json')]
        for key, value in dimensions.items():
            cmd += ['--' + key, str(value)]
        state['commands'].append(cmd + ['--check-config', '1'])
        config = preflight(cmd, engine, environment(engine))
        (stage / (engine + '-preflight.json')).write_text(json.dumps(config, indent=2) + '\n')
        if unopened.exists() or config['writers'] != 16 or config['transaction_callers'] != 96:
            raise RuntimeError('production preflight changed dimensions or opened a database')
    base = next(cmd for cmd in state['commands'] if cmd[0] == str(build / 'axiom-relational-mixed')
                and cmd[cmd.index('--db') + 1] == str(stage / 'axiom-explicit-pool'))
    diagnostic = [str(build / 'axiom-relational-mixed-diagnostic')] + base[1:] + [
        '--prior-results', str(stage / 'axiom-explicit-pool.jsonl')]
    run('diagnostic', diagnostic, json_output=True)
    rows = [json.loads(line) for line in (stage / 'diagnostic.jsonl').read_text().splitlines()]
    if (rows[-1]['event'] != 'diagnostic-complete' or rows[-1]['status'] != 'PASS' or
            sum(row['event'] == 'history-check' and row['status'] == 'PASS' for row in rows) != 2):
        raise RuntimeError('bounded continuation/history/reopen verification failed')
    return {name: digest(build / name) for name in targets}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--stage', choices=('focus', 'core', 'sanitizer', 'workload'), required=True)
    args = parser.parse_args()
    source, root = args.source.resolve(), args.root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    stage = root / args.stage
    stage.mkdir()
    build = root / ('sanitizer-build' if args.stage == 'sanitizer' else 'build')
    (stage / 'tmp').mkdir()
    env = os.environ.copy()
    env['TMPDIR'] = str(stage / 'tmp')
    if args.stage == 'sanitizer':
        env.update(ASAN_OPTIONS='detect_leaks=1:halt_on_error=1',
                   UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    frozen = sources(source)
    (stage / 'sources.json').write_text(json.dumps(frozen, indent=2) + '\n')
    state = dict(state='RUNNING', source=str(source), started_utc=utc(),
                 stage=args.stage, commands=[], configuration_changed=False)

    def save():
        (stage / 'status.json').write_text(json.dumps(state, indent=2) + '\n')

    def run(label, command, extra_env=None, json_output=False):
        state['step'] = label
        state['commands'].append(command)
        save()
        print(json.dumps(dict(step=label, root=str(stage))), flush=True)
        with (stage / (label + '.log')).open('w') as log:
            if json_output:
                with (stage / (label + '.jsonl')).open('w') as output:
                    subprocess.run(command, cwd=source, env=dict(env, **(extra_env or {})),
                                   stdout=output, stderr=log, check=True)
            else:
                subprocess.run(command, cwd=source, env=dict(env, **(extra_env or {})),
                               stdout=log, stderr=subprocess.STDOUT, check=True)
        if sources(source) != frozen:
            raise RuntimeError('source changed during qualification')
        if label == 'configure':
            configured_build = Path(command[command.index('-B') + 1])
            for name in ('CMakeCache.txt', 'compile_commands.json'):
                shutil.copy2(configured_build / name, stage / name)

    save()
    try:
        with LOCK.open('a') as lock:
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            if args.stage == 'workload':
                binaries = qualify_workload(source, root, stage, state, run)
                if sources(source) != frozen:
                    raise RuntimeError('source changed during workload qualification')
                state.update(state='PASS', finished_utc=utc(), source_files=len(frozen), binaries=binaries)
                print(json.dumps(dict(state='PASS', root=str(stage))), flush=True)
                return
            cmake = (source / 'CMakeLists.txt').read_text()
            registrations = dict(re.findall(
                r'add_test\(\s*NAME\s+([^\s)]+)\s+COMMAND\s+([^\s)]+)', cmake))
            checks = {'focus': FOCUS, 'core': CORE, 'sanitizer': SANITIZED}[args.stage]
            checks = list(dict.fromkeys(checks))
            missing = set(checks) - registrations.keys()
            if missing:
                raise RuntimeError('unregistered checks: ' + repr(sorted(missing)))
            targets = sorted({registrations[name] for name in checks})
            configure = ['cmake', '-S', str(source), '-B', str(build),
                         '-DCMAKE_BUILD_TYPE=' + ('Debug' if args.stage == 'sanitizer' else 'Release'),
                         '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON']
            configure += ['-D' + key + '=' + value for key, value in BUILD_OPTIONS.items()]
            configure += ['-DFETCHCONTENT_SOURCE_DIR_' + name.upper() + '=' +
                          str(DEPENDENCIES / (name + '-src'))
                          for name in ('xxhash', 'abseil', 'zstd', 'nlohmann_json')]
            if args.stage == 'sanitizer':
                flags = '-fsanitize=address,undefined -fno-omit-frame-pointer'
                configure += ['-DCMAKE_CXX_FLAGS=' + flags, '-DCMAKE_C_FLAGS=' + flags,
                              '-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined']
            run('configure', configure)
            run('build', ['cmake', '--build', str(build), '--target'] + targets + ['--parallel', '8'])
            state['checks'] = checks
            state['targets'] = targets
            run('checks', ['ctest', '--test-dir', str(build), '--output-on-failure', '-j1',
                           '-R', '^(' + '|'.join(checks) + ')$'])
            if args.stage == 'core':
                run('snapshot-fallback', [str(build / 'test_database_snapshots')],
                    {'AXIOM_SCAN_URING': '0'})
                run('transaction-fallback', [str(build / 'test_transaction_multiget')],
                    {'AXIOM_SCAN_URING': '0'})
                run('transient-retry', [str(build / 'test_database_snapshots')],
                    {'AXIOM_INJECT_IO_FAILS': '4', 'AXIOM_INJECT_IO_SITES': 'async-pwrite',
                     'AXIOM_INJECT_IO_PER_SITE': '4'})
                if (stage / 'transient-retry.log').read_text().count(
                        '[io-inject] injected EIO at async-pwrite') != 4:
                    raise RuntimeError('expected exactly four injected write failures')
            if args.stage == 'sanitizer':
                commands = json.loads((build / 'compile_commands.json').read_text())
                relevant = [c for c in commands if
                            Path(c['file']).resolve().is_relative_to(source) or
                            '/abseil-src/' in c['file']]
                if not relevant or any('-fsanitize=address,undefined' not in c['command']
                                       for c in relevant):
                    raise RuntimeError('inconsistent sanitizer instrumentation')
            state.update(state='PASS', finished_utc=utc(),
                         source_files=len(frozen), binaries={name: digest(build / name)
                                                            for name in targets})
    except BaseException as error:
        state.update(state='FAIL', failure=str(error), finished_utc=utc())
        raise
    finally:
        save()
    print(json.dumps(dict(state='PASS', root=str(stage))), flush=True)


if __name__ == '__main__':
    main()
