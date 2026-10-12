#!/usr/bin/env python3
"""Freeze and qualify only the recovery candidate after the tracked comparison."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import shlex
import signal
import subprocess
import sys
import time

from run_batch_cases import ENVIRONMENT, save, utc
from run_snapshot_reopen import BASELINE, PRIOR_UNIT
from snapshot_profile import PROFILE_PATH, check_service
from snapshot_raw_lifecycle import identity_idle, output, require

RECOVERY_TESTS = ('replay_batch', 'replay_bulk', 'packed_route_stream', 'database_file_identity',
                  'database_snapshots', 'trl_frontier_multiplicity',
                  'widen_run_order', 'bottom_epoch_crash_recovery', 'run_generation')
CHANGED_FILES = ('include/replay_batch.h', 'tests/test_replay_batch.cpp',
                 'tests/test_replay_bulk.cpp', 'bench/workloads/snapshot_engine.h',
                 'bench/workloads/snapshot_reads.cpp', 'bench/workloads/run_snapshot_cases.py',
                 'bench/workloads/validate_snapshot_reads.py', 'bench/workloads/test_snapshot_profile.py',
                 'bench/workloads/run_snapshot_reopen.py')


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def freeze(working, source):
    baseline = json.loads((BASELINE / 'axiom/manifest.json').read_text())
    require(sha(PROFILE_PATH) == baseline['production_profile_sha256'], 'production profile changed')
    for name, digest in baseline['sources'].items():
        relative = Path(name)
        require(not relative.is_absolute() and '..' not in relative.parts, 'invalid source manifest path')
        original = BASELINE / 'source' / relative
        require(sha(original) == digest, 'frozen baseline source changed: ' + name)
        target = source / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(original, target)
    # Later worktree M6/M7 changes stay outside this comparison. Replace only
    # Replay's complete function, which includes its recovery-local file type.
    name = 'src/trl_map.cpp'
    old = (source / name).read_text()
    candidate = (working / name).read_text()
    begin, end = 'bool TRLMap::Replay() {', 'size_t TRLMap::GetSerializedChunkSizeLocked('
    for text in (old, candidate):
        require(text.count(begin) == 1 and text.count(end) == 1, 'unexpected replay source boundaries')
    replacement = candidate[candidate.index(begin):candidate.index(end)]
    (source / name).write_text('#include "replay_batch.h"\n' +
        old[:old.index(begin)] + replacement + old[old.index(end):])
    # Startup-only pipeline loan: port these exact API/call-site edits without
    # importing unrelated M6/M7 worktree changes into the retained-data run.
    def replace_exact(path, old_text, new_text, count=1):
        target = source / path
        content = target.read_text()
        require(content.count(old_text) == count, 'unexpected startup loan anchor: ' + path)
        target.write_text(content.replace(old_text, new_text))

    replace_exact('include/trl_map.h', '                    uint32_t regenerationKeffFloor = 0);',
        '                    uint32_t regenerationKeffFloor = 0,\n                    size_t replayPipelineBytes = 0);', 2)
    replace_exact('include/trl_map.h', '    double replay_target_fpr_ = 0.0;',
        '    double replay_target_fpr_ = 0.0;\n    // Startup-only loan; Replay releases its workspace before memtables start.\n    size_t replay_pipeline_bytes_ = 0;')
    replace_exact('src/trl_map.cpp', '               uint32_t regenerationKeffFloor)',
        '               uint32_t regenerationKeffFloor, size_t replayPipelineBytes)', 2)
    replace_exact('src/trl_map.cpp', '      replay_target_fpr_(replayTargetFpr),',
        '      replay_target_fpr_(replayTargetFpr),\n      replay_pipeline_bytes_(replayPipelineBytes),', 2)
    loan_guard = candidate_database = (working / 'src/database.cpp').read_text()
    begin_loan = '    // Replay owns startup staging only until its constructor returns.'
    end_loan = '    if (!config_.size_tiered) {\n        // layout.meta is written only'
    require(loan_guard.count(begin_loan) == 1 and loan_guard.count(end_loan) == 1,
            'missing startup loan ownership guard')
    loan_guard = loan_guard[loan_guard.index(begin_loan):loan_guard.index(end_loan)]
    replace_exact('src/database.cpp', end_loan, loan_guard + end_loan)
    replace_exact('src/database.cpp',
        '            1, config_.data_directory, false,\n            config_.trlmap_governor_fpr);',
        '            1, config_.data_directory, false,\n            config_.trlmap_governor_fpr, 0,\n            config_.memtable_pipeline_budget_bytes);')
    replace_exact('src/database.cpp',
        '            config_.trlmap_governor_fpr,\n            front_regeneration_keff_floor_);',
        '            config_.trlmap_governor_fpr,\n            front_regeneration_keff_floor_,\n            config_.memtable_pipeline_budget_bytes);')
    replace_exact('src/rolling_tiers.cpp',
        '    trl_map_ = std::make_unique<TRLMap>(seeds, 1, config_.data_directory, false,\n        config_.trlmap_governor_fpr);',
        '    trl_map_ = std::make_unique<TRLMap>(seeds, 1, config_.data_directory, false,\n        config_.trlmap_governor_fpr, 0, config_.memtable_pipeline_budget_bytes);')
    for name in CHANGED_FILES:
        target = source / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(working / name, target)
    return baseline


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--unit', required=True)
    parser.add_argument('--reuse-build', type=Path,
                        help='Reuse identical compiled artifacts after a qualification-wrapper correction')
    args = parser.parse_args()
    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked qualification received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    root = args.output.resolve()
    working = Path(__file__).resolve().parents[2]
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        prior = json.loads((BASELINE / 'comparison.json').read_text())
        require(prior['state'] == 'PASS' and prior['unit'] == PRIOR_UNIT and
                prior['service_pid'] == 3002904, 'comparison is incomplete or its identity changed')
        require(output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'MainPID', '--value') == '0' and
                output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'ActiveState', '--value') == 'inactive',
                'comparison service is still active')
        check_service(args.unit)
        identity_idle()
        root.mkdir()
        source, build = root / 'source', root / 'build'
        started = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
        state = {'state': 'RUNNING', 'started_utc': started, 'unit': args.unit,
                 'service_pid': os.getpid(), 'baseline': str(BASELINE)}

        def tracked(value):
            (root / 'tracked-service.status').write_text(
                f'state={value}\nunit={args.unit}\nservice_scope=user\nstarted_utc={started}\n'
                f'service_pid={os.getpid()}\nresult_dir={root}\n')

        fixture_environment = {k: v for k, v in os.environ.items()
                               if not k.startswith('AXIOM_') and k not in ('LD_PRELOAD', 'MALLOC_CONF')}
        fixture_environment['TMPDIR'] = '/mnt/nvme1'
        environment = dict(fixture_environment)
        environment.update(ENVIRONMENT)

        def run(name, command, env=None):
            state['active_step'] = name
            save(root / 'qualification-status.json', state)
            with (root / (name + '.log')).open('x') as log:
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                               env=environment if env is None else env, check=True)
            print(name + ' PASS', flush=True)

        tracked('RUNNING')
        save(root / 'qualification-status.json', state)
        try:
            baseline = freeze(working, source)
            save(root / 'source-receipt.json', {
                'baseline': str(BASELINE), 'baseline_binary_sha256': baseline['binary_sha256'],
                'changed_files': ['src/trl_map.cpp', 'include/trl_map.h',
                                  'src/database.cpp', 'src/rolling_tiers.cpp', *CHANGED_FILES],
                'production_profile_sha256': baseline['production_profile_sha256'],
                'working_tree': str(working), 'frozen_utc': utc()})
            harness = root / 'qualification-source'
            harness.mkdir()
            cmake = ['cmake_minimum_required(VERSION 3.16)',
                     'project(axiom-replay-qualification LANGUAGES C CXX)',
                     'add_subdirectory(../source/bench/workloads workloads)',
                     'enable_testing()']
            for test in RECOVERY_TESTS:
                target = 'test-' + test.replace('_', '-')
                cmake += [f'add_executable({target} ../source/tests/test_{test}.cpp)',
                          f'target_compile_features({target} PRIVATE cxx_std_17)',
                          f'target_link_libraries({target} PRIVATE axiom_core)',
                          f'add_test(NAME {test} COMMAND {target})',
                          f'set_tests_properties({test} PROPERTIES TIMEOUT 180)']
            parallel_timeout = 3 * 180  # Three complete representation oracles.
            cmake += ['add_test(NAME replay_bulk_parallel COMMAND test-replay-bulk --parallel-input)',
                      f'set_tests_properties(replay_bulk_parallel PROPERTIES TIMEOUT {parallel_timeout})',
                      'add_test(NAME database_snapshots_streaming COMMAND test-database-snapshots)',
                      'set_tests_properties(database_snapshots_streaming PROPERTIES TIMEOUT 180 ENVIRONMENT "AXIOM_ROUTE_STREAMING=1")']
            (harness / 'CMakeLists.txt').write_text('\n'.join(cmake) + '\n')
            shutil.copy2(__file__, root / Path(__file__).name)
            run('configure', ['cmake', '-S', str(harness), '-B', str(build),
                '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                '-DAXIOM_USE_JEMALLOC=OFF', '-DAXIOM_WORKLOADS_ROCKSDB=ON',
                '-DRocksDB_DIR=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install/lib/cmake/rocksdb',
                *[f'-DFETCHCONTENT_SOURCE_DIR_{name.upper()}=/home/ubuntu/axiom-cpp/build/_deps/{name.lower()}-src'
                  for name in ('ABSEIL', 'NLOHMANN_JSON', 'XXHASH', 'ZSTD')]])
            retry_parallel_timeout = False
            if args.reuse_build:
                previous = args.reuse_build.resolve()
                old_state = json.loads((previous / 'qualification-status.json').read_text())
                require(old_state['state'] == 'FAILED' and old_state.get('active_step') == 'recovery-tests',
                        'reuse requires a completed build followed by failed recovery qualification')
                old_sources = {str(p.relative_to(previous / 'source')): sha(p)
                               for p in (previous / 'source').rglob('*') if p.is_file()}
                new_sources = {str(p.relative_to(source)): sha(p)
                               for p in source.rglob('*') if p.is_file()}
                source_changes = {name for name in old_sources.keys() | new_sources.keys()
                                  if old_sources.get(name) != new_sources.get(name)}
                fixture_changed = source_changes == {'tests/test_replay_bulk.cpp'}
                require(not source_changes or fixture_changed, 'cannot reuse binaries after engine source changes')
                if fixture_changed:
                    before = (previous / 'source/tests/test_replay_bulk.cpp').read_text()
                    after = (source / 'tests/test_replay_bulk.cpp').read_text()
                    old_check = '        if (wide || skew_population)'
                    new_check = '''        // The boundary fixture ends only a few records past capacity, so
        // mean presizing may cover every final append. Dedicated wide/skew
        // fixtures require growth; all boundary fixtures still require trim.
        if (input_reader_lanes != 0)
            Require(metric("trimmed-chunks=") > 0, "boundary fixture did not exercise final trimming");
        if ((wide && input_reader_lanes == 0) || skew_population)'''
                    require(before.count(old_check) == 1 and before.replace(old_check, new_check) == after,
                            'fixture changed beyond the boundary-only growth expectation')
                old_cmake = (previous / 'qualification-source/CMakeLists.txt').read_text()
                new_cmake = (harness / 'CMakeLists.txt').read_text()
                timeout_before = 'set_tests_properties(replay_bulk_parallel PROPERTIES TIMEOUT 180)'
                timeout_after = f'set_tests_properties(replay_bulk_parallel PROPERTIES TIMEOUT {parallel_timeout})'
                if old_cmake != new_cmake:
                    require(old_cmake.count(timeout_before) == 1 and
                            old_cmake.replace(timeout_before, timeout_after) == new_cmake,
                            'qualification build definition changed beyond the three-case timeout')
                    failed_tests = (previous / 'build/Testing/Temporary/LastTestsFailed.log').read_text().splitlines()
                    require(failed_tests == ['10:replay_bulk_parallel'], 'unexpected failed recovery gates')
                    recovery_log = (previous / 'recovery-tests.log').read_text()
                    for test in (*RECOVERY_TESTS, 'database_snapshots_streaming'):
                        require(any((' ' + test + ' ') in line and ' Passed ' in line
                                    for line in recovery_log.splitlines()),
                                'cannot reuse an unpassed recovery gate: ' + test)
                    require('replay_bulk_parallel .............***Timeout' in recovery_log,
                            'parallel fixture failure was not a timeout')
                    retry_parallel_timeout = True
                old_commands = (previous / 'build/compile_commands.json').read_text()
                require(old_commands.replace(str(previous), str(root)) ==
                        (build / 'compile_commands.json').read_text(), 'compiled flags or inputs changed')
                artifacts = [f'workloads/{name}' for name in
                             ('axiom-snapshot-reads', 'rocksdb-snapshot-reads', 'test-concurrent-read-phase')]
                artifacts += ['test-' + name.replace('_', '-') for name in RECOVERY_TESTS]
                digests = {}
                for name in artifacts:
                    origin, target = previous / 'build' / name, build / name
                    require(origin.is_file() and os.access(origin, os.X_OK), 'compiled artifact missing: ' + name)
                    shutil.copy2(origin, target)
                    digests[name] = sha(target)
                    require(digests[name] == sha(origin), 'compiled artifact copy differs')
                fixture_archives = {}
                if fixture_changed:
                    # Recompile only the corrected test translation unit using
                    # CMake's exact command, then link identical engine archives.
                    commands = json.loads((build / 'compile_commands.json').read_text())
                    command = next(item['command'] for item in commands
                                   if item['file'] == str(source / 'tests/test_replay_bulk.cpp'))
                    compile_args = shlex.split(command)
                    (build / compile_args[compile_args.index('-o') + 1]).parent.mkdir(parents=True, exist_ok=True)
                    link_args = shlex.split((build / 'CMakeFiles/test-replay-bulk.dir/link.txt').read_text())
                    for name in link_args:
                        if not name.endswith('.a'): continue
                        require(not Path(name).is_absolute() and '..' not in Path(name).parts,
                                'unexpected fixture archive path')
                        origin, target = previous / 'build' / name, build / name
                        target.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copy2(origin, target)
                        fixture_archives[name] = sha(target)
                        require(fixture_archives[name] == sha(origin), 'fixture archive copy differs')
                    with (root / 'corrected-fixture-build.log').open('x') as log:
                        for command in (compile_args, link_args):
                            subprocess.run(command, cwd=build, stdout=log, stderr=subprocess.STDOUT,
                                           env=fixture_environment, check=True)
                    digests['test-replay-bulk'] = sha(build / 'test-replay-bulk')
                save(root / 'reused-build.json', {'previous_qualification': str(previous),
                    'previous_status': old_state, 'artifacts': digests,
                    'source_hashes_equal': not source_changes, 'engine_source_hashes_equal': True,
                    'fixture_source_changes': sorted(source_changes), 'fixture_archives': fixture_archives,
                    'compile_commands_equal_after_path_relocation': True,
                    'reused_recovery_log_sha256': sha(previous / 'recovery-tests.log') if retry_parallel_timeout else None,
                    'reused_recovery_tests': [*RECOVERY_TESTS, 'database_snapshots_streaming'] if retry_parallel_timeout else [],
                    'purpose': 'Correct three-case fixture timeout; preserve all checks and reuse identical binaries' if retry_parallel_timeout
                               else 'Correct recovery-fixture environment isolation; engine binaries unchanged'})
            else:
                run('build', ['cmake', '--build', str(build), '--target',
                    'axiom-snapshot-reads', 'rocksdb-snapshot-reads', 'test-concurrent-read-phase',
                    *['test-' + name.replace('_', '-') for name in RECOVERY_TESTS], '-j8'])
            recovery_selection = ['-R', '^replay_bulk_parallel$'] if retry_parallel_timeout else [
                '-E', '^(database_nowal_rotation|fuzzer|zstreamtest)$']
            run('recovery-tests', ['ctest', '--test-dir', str(build), '--output-on-failure', '-j1',
                *recovery_selection], env=fixture_environment)
            run('concurrent-reader-test', [str(build / 'workloads/test-concurrent-read-phase')])
            sources = {str(path.relative_to(source)): sha(path)
                       for path in sorted(source.rglob('*')) if path.is_file()}
            for engine in ('axiom', 'rocksdb'):
                packet = root / engine
                packet.mkdir()
                binary = engine + '-snapshot-reads'
                shutil.copy2(build / 'workloads' / binary, packet / binary)
                for path in (source / 'bench/workloads').glob('*.py'):
                    shutil.copy2(path, packet / path.name)
                shutil.copy2(source / 'bench/workloads' / PROFILE_PATH.name, packet / PROFILE_PATH.name)
                for name in ('CMakeCache.txt', 'compile_commands.json'):
                    shutil.copy2(build / name, packet / name)
                manifest = {'engine': engine, 'binary_sha256': sha(packet / binary),
                    'source_directory': str(source), 'sources': sources,
                    'qualification_cmake_sha256': sha(harness / 'CMakeLists.txt'),
                    'production_profile_sha256': sha(packet / PROFILE_PATH.name),
                    'workload': 'snapshot-reads-v4', 'additional_driver': 'snapshot-reopen-v1',
                    'read_callers': 96, 'read_seconds': 60, 'baseline': str(BASELINE)}
                save(packet / 'manifest.json', manifest)
                run(engine + '-configuration', [sys.executable, str(packet / 'test_snapshot_profile.py'),
                    '--binary', str(packet / binary)], env=fixture_environment)
                run(engine + '-qualification', [sys.executable, str(packet / 'run_snapshot_cases.py'),
                    str(packet), 'qualify', '--engine', engine])
                save(packet / 'status.json', {'state': 'PASS', 'binary_sha256': manifest['binary_sha256']})
            state.update(state='PASS', finished_utc=utc())
            state.pop('active_step', None)
        except BaseException as error:
            state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED',
                         failure=str(error), finished_utc=utc())
            raise
        finally:
            save(root / 'qualification-status.json', state)
            tracked('EXITED')


if __name__ == '__main__':
    main()
