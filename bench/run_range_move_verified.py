#!/usr/bin/env python3
"""Run one sealed baseline/candidate pair of the 100M directory range move.

Consumes root's prebuilt/qualified arm manifests; never builds, formats, trims,
or opens a raw device. The only permitted source delta is database_ingest.cpp.
Successful DB directories are inventoried then removed; failures are retained.
See --help and docs/production/continuation/20261104-ingest-concurrency-decision.md.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time


SCHEMA = 'axiom-range-move-arm-v1'
LOCK = Path('/mnt/nvme1/.axiom-benchmark.lock')
SOURCE_DELTA = 'src/database_ingest.cpp'
REQUIRED_SOURCES = {
    'bench/range_move_bench.cpp', 'bench/range_move_live.h',
    'bench/run_range_move_verified.py', 'bench/guard_benchmark_measurement.sh',
    'bench/sample_axiom_io.py', 'include/axiom/options.h', 'src/db_options.cpp', SOURCE_DELTA,
}
ALLOWED_ENV = {'PATH', 'LANG', 'LC_ALL', 'TZ', 'MALLOC_ARENA_MAX'}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def parse_stdout_records(text, label='native stdout'):
    """Extract typed JSON records without rewriting mixed legacy stdout.

    Object/array-looking lines must be valid records; a damaged record must
    never disappear as though it were an ordinary diagnostic line.
    """
    def invalid_constant(value):
        raise ValueError(f'nonfinite JSON constant: {value}')

    records = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.lstrip().startswith(('{', '[')):
            continue
        try:
            record = json.loads(line, parse_constant=invalid_constant)
        except ValueError as error:
            raise ValueError(f'{label}:{number}: malformed JSON record: {error}') from error
        if not isinstance(record, dict) or not isinstance(record.get('type'), str) or not record['type']:
            raise ValueError(f'{label}:{number}: expected a typed JSON object record')
        records.append(record)
    return records


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def digest(path):
    result = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            result.update(block)
    return result.hexdigest()


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, sort_keys=True, indent=2) + '\n')
    temporary.replace(path)


def inside(path, directory):
    return path == directory or directory in path.parents


def artifact(item):
    path = Path(item['path'])
    require(path.is_absolute() and path.is_file(), f'missing absolute artifact: {path}')
    require(re.fullmatch(r'[0-9a-f]{64}', item['sha256']) is not None, 'invalid artifact digest')
    require(digest(path) == item['sha256'], f'artifact hash changed: {path}')
    return path.resolve()


def verify_arm(path, role):
    arm = json.loads(path.read_text())
    require(arm.get('schema') == SCHEMA and arm.get('role') == role, f'wrong arm schema/role: {path}')
    source, build = Path(arm['source_root']).resolve(), Path(arm['build_root']).resolve()
    require(source.is_dir() and build.is_dir() and not inside(build, source), 'separate frozen source/build roots required')
    sources = arm['source_files']
    require(REQUIRED_SOURCES <= sources.keys(), 'source seal omits workload/configuration inputs')
    for relative, expected in sources.items():
        candidate = source / relative
        require(not Path(relative).is_absolute() and '..' not in Path(relative).parts and
                inside(candidate.resolve(), source), 'source seal escapes its root')
        require(candidate.is_file() and digest(candidate) == expected, f'source changed: {candidate}')
    # Account for untracked/new source too; a seal is a complete frozen tree.
    actual = {str(p.relative_to(source)) for p in source.rglob('*') if p.is_file()
              and '.git' not in p.relative_to(source).parts and '__pycache__' not in p.relative_to(source).parts}
    require(actual == set(sources), 'source inventory has missing or additional files')
    binary = artifact(arm['binary'])
    require(inside(binary, build) and os.access(binary, os.X_OK), 'binary must belong to its sealed build')
    inputs = [artifact(item) for item in arm['link_inputs']]
    require(len(set(inputs)) == len(inputs), 'duplicate sealed link input')
    for name in ('libaxiom_core.a', 'librinne_rt.a'):
        matches = [p for p in inputs if p.name == name]
        require(len(matches) == 1 and inside(matches[0], build), f'{name} must come exactly once from this build')
    command = artifact(arm['link_command'])
    consumed = []
    for token in shlex.split(command.read_text()):
        if token.endswith(('.a', '.o', '.so')):
            file = Path(token)
            consumed.append((file if file.is_absolute() else build / file).resolve())
    require(set(consumed) == set(inputs) and len(consumed) == len(inputs), 'link command and sealed consumed files differ')
    for key in ('build_evidence', 'qualification'):
        proof = json.loads(artifact(arm[key]).read_text())
        require(proof.get('state', proof.get('status')) in ('PASS', 'PASSED'), f'{key} has no passing gate')
        require(Path(proof['source']).resolve() == source, f'{key} qualifies another source')
        if key == 'build_evidence':
            require(proof['source_files'] == sources and proof['build_settings'] == arm['build_settings'],
                    'build gate source/settings differ from the arm')
            for record in ('cache', 'core_flags', 'compile_commands', 'link'):
                artifact(proof[record])
            require(proof['dependency_manifest'] == arm['dependency_manifest'], 'build dependency seal differs')
        else:
            require(proof['binary'] == arm['binary'], 'qualification tested another binary')
            for record in ('junit', 'harness', 'cleanup'):
                artifact(proof[record])
    dependencies = json.loads(artifact(arm['dependency_manifest']).read_text())
    require(set(dependencies) == {'abseil', 'nlohmann_json', 'xxhash', 'zstd'}, 'dependency seal is incomplete')
    for dependency in dependencies.values():
        directory = Path(dependency['source_root']).resolve()
        files = dependency['source_files']
        actual = {str(p.relative_to(directory)) for p in directory.rglob('*') if p.is_file()
                  and '.git' not in p.relative_to(directory).parts and '__pycache__' not in p.relative_to(directory).parts}
        require(actual == set(files), 'dependency inventory changed')
        for name, expected in files.items():
            path = directory / name
            require(not Path(name).is_absolute() and '..' not in Path(name).parts and
                    inside(path.resolve(), directory) and digest(path) == expected, 'dependency input changed')
    settings = arm['build_settings']
    require(settings.get('build_type') == 'Release' and settings.get('allocator') == 'glibc' and
            settings.get('instrumented') is False, 'validated uninstrumented glibc Release build required')
    require('-fsanitize' not in json.dumps(settings), 'sanitizer build is not a timing control')
    environment = arm['environment']
    require(set(environment) <= ALLOWED_ENV and environment.get('MALLOC_ARENA_MAX') == '16' and
            environment.get('PATH') and all(isinstance(v, str) for v in environment.values()),
            'explicit minimal environment with MALLOC_ARENA_MAX=16 required')
    return arm


def verify_pair(baseline_path, candidate_path):
    baseline, candidate = verify_arm(baseline_path, 'baseline'), verify_arm(candidate_path, 'candidate')
    require(baseline['source_files'].keys() == candidate['source_files'].keys(), 'source inventories differ')
    changed = [name for name in baseline['source_files'] if baseline['source_files'][name] != candidate['source_files'][name]]
    require(changed == [SOURCE_DELTA], f'expected only the pre-drain ingestion substitution, got {changed}')
    require(baseline['build_settings'] == candidate['build_settings'], 'build settings differ')
    require(baseline['environment'] == candidate['environment'], 'arm environments differ')
    require(baseline['dependency_manifest'] == candidate['dependency_manifest'], 'arm dependencies differ')
    require(digest(Path(__file__).resolve()) == baseline['source_files']['bench/run_range_move_verified.py'],
            'executing runner differs from sealed runner')
    return baseline, candidate


def verify_selected(args):
    require(digest(args.baseline_manifest) == args.baseline_sha256 and
            digest(args.candidate_manifest) == args.candidate_sha256, 'selected arm manifest changed')
    return verify_pair(args.baseline_manifest, args.candidate_manifest)


def competitors(exclude=()):
    blocked = {'cmake', 'ninja', 'make', 'gmake', 'c++', 'g++', 'cc1plus', 'clang', 'clang++',
               'ctest', 'ycsb', 'db_bench', 'range_move_benc', 'range_move_bench', 'axiomd',
               'perf', 'strace', 'ltrace', 'gdb', 'valgrind', 'heaptrack', 'bpftrace'}
    rows = subprocess.check_output(['ps', '-eo', 'pid=,comm='], text=True)
    found = []
    for line in rows.splitlines():
        pid, command = line.split()
        if int(pid) not in exclude and (command in blocked or command.startswith('test_')):
            found.append(line.strip())
    return found


def process_sample(pid, expected_start=None):
    proc = Path('/proc') / str(pid)
    fields = (proc / 'stat').read_text().rsplit(') ', 1)[1].split()
    start = int(fields[19])
    require(expected_start is None or start == expected_start, 'benchmark process identity changed')
    status = {}
    for line in (proc / 'status').read_text().splitlines():
        name, _, value = line.partition(':')
        if name in ('VmRSS', 'VmHWM', 'VmSize', 'RssAnon', 'RssFile', 'RssShmem', 'Threads', 'TracerPid'):
            status[name] = int(value.split()[0])
    io = {key: int(value) for key, value in
          (line.split(':', 1) for line in (proc / 'io').read_text().splitlines())}
    return {'mono_ns': time.monotonic_ns(), 'pid': pid, 'start_ticks': start,
            'user_ticks': int(fields[11]), 'system_ticks': int(fields[12]), 'status': status, 'io': io}


def stop_process(process, group=False):
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM) if group else process.terminate()
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL) if group else process.kill()
        process.wait(timeout=10)
    except ProcessLookupError:
        process.wait()


def census(root):
    result = {}
    if not root.exists():
        return result
    for component in sorted(root.iterdir()):
        require(component.is_dir() and not component.is_symlink(), 'unexpected DB root entry')
        files = logical = allocated = 0
        for parent, directories, names in os.walk(component, followlinks=False):
            for name in directories + names:
                require(not (Path(parent) / name).is_symlink(), 'unexpected DB symlink during inventory')
            for name in names:
                info = (Path(parent) / name).stat()
                files += 1
                logical += info.st_size
                allocated += info.st_blocks * 512
        result[component.name] = {'files': files, 'logical_bytes': logical, 'allocated_bytes': allocated}
    return result


def retain_metadata(database, packet):
    destination = packet / 'database-metadata'
    destination.mkdir()
    for name in ('a', 'b'):
        source = database / name
        target = destination / name
        target.mkdir()
        pointer = (source / 'CURRENT_OPTIONS').read_text().strip()
        require(re.fullmatch(r'OPTIONS-[0-9]+', pointer), 'invalid recorded options pointer')
        for filename in ('IDENTITY', 'CURRENT_OPTIONS', pointer, 'CFREGISTRY'):
            item = source / filename
            require(item.is_file() and not item.is_symlink() and item.stat().st_size < 1048576,
                    f'missing or unexpected metadata fixture: {item}')
            shutil.copyfile(item, target / filename)


def run_arm(arm, args, packet, database):
    packet.mkdir()
    source = Path(arm['source_root'])
    argv = [arm['binary']['path'], '--live-destination', '--db-root', str(database),
            '--report-root', str(packet), '--keys', str(args.keys), '--value-bytes', '100',
            '--writer-key-window', str(args.keys), '--batch-size', '1000', '--writers', '1',
            '--warmup-timeout-seconds', str(args.warmup_timeout_seconds)]
    save(packet / 'invocation.json', {'argv': argv, 'environment': arm['environment'], 'started_utc': utc(),
                                    'database_root': str(database), 'binary_sha256': arm['binary']['sha256']})
    child = sampler = guard = None
    usage = None
    result = {'state': 'RUNNING'}
    begin = time.monotonic()
    initial_free = shutil.disk_usage(args.db_parent).free
    minimum_free = initial_free
    try:
        with (packet / 'phases.jsonl').open('x') as output, (packet / 'stderr.log').open('x') as errors, \
                (packet / 'resources.jsonl').open('x') as resources, \
                (packet / 'observer.log').open('x') as observer:
            child = subprocess.Popen(argv, cwd=packet, env=arm['environment'], stdout=output, stderr=errors,
                                     start_new_session=True)
            ident = process_sample(child.pid)
            save(packet / 'native-identity.json', ident)
            sampler = subprocess.Popen([sys.executable, str(source / 'bench/sample_axiom_io.py'), str(child.pid),
                                        str(packet / 'io.tsv'), '--start-ticks', str(ident['start_ticks']),
                                        '--device', 'nvme1n1', '--interval-ms', '250'], stdout=observer, stderr=observer)
            guard = subprocess.Popen(['bash', str(source / 'bench/guard_benchmark_measurement.sh'), str(child.pid),
                                      str(packet / 'measurement.status'), '1'], stdout=observer, stderr=observer)
            last_competitor_check = 0
            while True:
                done, status, usage = os.wait4(child.pid, os.WNOHANG)
                if done:
                    child.returncode = os.waitstatus_to_exitcode(status)
                    break
                require(time.monotonic() - begin < args.timeout_seconds, 'arm exceeded the lifecycle deadline')
                if time.monotonic() - last_competitor_check >= 1:
                    require(not competitors((child.pid,)), 'competing build/test/measurement appeared during arm')
                    last_competitor_check = time.monotonic()
                try:
                    row = process_sample(child.pid, ident['start_ticks'])
                    require(row['status'].get('TracerPid', 0) == 0, 'benchmark was attached by a tracer')
                    row['filesystem_free_bytes'] = shutil.disk_usage(args.db_parent).free
                    minimum_free = min(minimum_free, row['filesystem_free_bytes'])
                    resources.write(json.dumps(row, separators=(',', ':')) + '\n')
                    resources.flush()
                except (FileNotFoundError, ProcessLookupError):
                    pass
                time.sleep(.25)
            result = {'state': 'EXITED', 'exit_code': child.returncode, 'wall_seconds': time.monotonic() - begin,
                      'user_seconds': usage.ru_utime, 'system_seconds': usage.ru_stime, 'peak_rss_kib': usage.ru_maxrss,
                      'major_faults': usage.ru_majflt, 'minor_faults': usage.ru_minflt,
                      'filesystem_input_blocks': usage.ru_inblock, 'filesystem_output_blocks': usage.ru_oublock,
                      'voluntary_context_switches': usage.ru_nvcsw, 'involuntary_context_switches': usage.ru_nivcsw,
                      'filesystem_initial_free_bytes': initial_free, 'filesystem_minimum_free_bytes_observed': minimum_free,
                      'filesystem_maximum_growth_bytes_observed': initial_free - minimum_free,
                      'filesystem_sampling_note': '250ms volume-wide samples include reports and any unrelated volume activity; not an exact per-DB peak.'}
            save(packet / 'native-result.json', result)
            require(child.returncode == 0, f'benchmark exited {child.returncode}')
            require(sampler.wait(timeout=10) == 0, 'I/O observer failed')
            require(guard.wait(timeout=10) == 0, 'measurement guard rejected the arm')
        guard_text = (packet / 'measurement.status').read_text()
        require('state=VALID_COMPLETE\n' in guard_text, 'measurement guard did not complete cleanly')
        rows = parse_stdout_records((packet / 'phases.jsonl').read_text(), str(packet / 'phases.jsonl'))
        require(rows[-1].get('type') == 'result' and rows[-1].get('status') == 'PASS', 'missing verified lifecycle result')
        phases = {row['step']: row for row in rows if row.get('type') == 'phase'}
        require({'load', 'export', 'ingest', 'writer-stop', 'flush-destination', 'close-destination', 'close-source',
                 'durable-lifecycle', 'verify-reopened-destination', 'verify-reopened-source',
                 'close-reopened-destination', 'close-reopened-source', 'verified-lifecycle'} <= phases.keys(),
                'incomplete durable/reopen accounting')
        profile = [row for row in rows if row.get('type') == 'profile']
        require(len(profile) == 1 and profile[0]['keys'] == args.keys and profile[0]['writer_key_window'] == args.keys and
                profile[0]['value_bytes'] == 100 and profile[0]['writers'] == 1 and profile[0]['wal'] is False,
                'executed workload differs from its sealed plan')
        writer = json.loads((packet / 'writer-summary.json').read_text())
        require(writer['acknowledged_operations'] == rows[-1]['acknowledged_operations'] and
                writer['acknowledged_operations'] > 0 and writer['peak_immutable_sets_observed'] > 0,
                'missing foreground acknowledgment/warmup evidence')
        result.update(state='VERIFIED', phases=phases, writer=writer,
                      writer_ingest_interval=next(row for row in rows if row.get('type') == 'writer-ingest-interval'))
        result['storage_after_close'] = census(database)
        retain_metadata(database, packet)
        verify_selected(args)  # Provenance failure must retain the DB too.
        save(packet / 'native-result.json', result)
        # Retain all non-DB artifacts. Delete exactly the unique fresh DB root
        # chosen by this controller, only after both databases verified reopen.
        require(database.parent == args.db_parent and not database.is_symlink(), 'cleanup target changed')
        shutil.rmtree(database)
        require(not database.exists(), 'DB cleanup incomplete')
        save(packet / 'cleanup.json', {'state': 'REMOVED', 'path': str(database), 'completed_utc': utc(),
                                     'inventory': result['storage_after_close']})
        return result
    except BaseException as error:
        stop_process(child, group=True)
        result.update(state='FAILED', error=str(error), evidence_retained=True,
                      wall_seconds=time.monotonic() - begin, database_root=str(database))
        save(packet / 'native-result.json', result)
        raise
    finally:
        stop_process(sampler)
        stop_process(guard)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline-manifest', type=Path, required=True)
    parser.add_argument('--candidate-manifest', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--db-parent', type=Path, required=True)
    parser.add_argument('--keys', type=int, required=True, help='representative profile requires 100000000')
    parser.add_argument('--minimum-free-bytes', type=int, required=True, help='explicit capacity guard including compaction scratch')
    parser.add_argument('--timeout-seconds', type=int, required=True, help='deadline per complete arm, including verification')
    parser.add_argument('--warmup-timeout-seconds', type=int, required=True)
    parser.add_argument('--order', choices=('baseline,candidate', 'candidate,baseline'), required=True)
    args = parser.parse_args()
    require(args.keys == 100000000, 'representative runner requires the historical 100M source/window')
    require(args.minimum_free_bytes >= 60000000000, 'capacity guard must cover at least 60GB before additional scratch allowance')
    require(0 < args.warmup_timeout_seconds <= args.timeout_seconds <= 86400, 'invalid bounded lifecycle deadlines')
    require(args.warmup_timeout_seconds <= 3600, 'warmup deadline exceeds workload guard')
    args.out, args.db_parent = args.out.resolve(), args.db_parent.resolve()
    require(not inside(args.out, args.db_parent) and not inside(args.db_parent, args.out), 'report and DB trees overlap')
    require(inside(args.db_parent, Path('/mnt/nvme1')) and re.fullmatch(r'[A-Za-z0-9_.-]+', args.out.name),
            'DB parent must use the historical nvme1 directory filesystem; use a simple unique run name')
    args.db_parent.mkdir(parents=True, exist_ok=True)
    mount = subprocess.check_output(['findmnt', '-n', '-o', 'SOURCE', '-T', str(args.db_parent)], text=True).strip()
    require(mount == '/dev/nvme1n1', f'wrong directory storage device: {mount}')
    with LOCK.open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(not competitors(), f'competing build/test/measurement process: {competitors()}')
        baseline, candidate = verify_pair(args.baseline_manifest, args.candidate_manifest)
        args.baseline_sha256 = digest(args.baseline_manifest)
        args.candidate_sha256 = digest(args.candidate_manifest)
        arms = {'baseline': baseline, 'candidate': candidate}
        require(not args.out.exists(), 'report root already exists')
        args.out.mkdir(parents=True)
        save(args.out / 'baseline-manifest.json', baseline)
        save(args.out / 'candidate-manifest.json', candidate)
        save(args.out / 'plan.json', {'schema': 'axiom-range-move-pair-v1', 'started_utc': utc(),
             'runner_sha256': digest(__file__), 'argv': sys.argv, 'order': args.order.split(','),
             'source_delta': [SOURCE_DELTA], 'environment': baseline['environment'],
             'baseline_manifest': str(args.baseline_manifest.resolve()), 'baseline_sha256': args.baseline_sha256,
             'candidate_manifest': str(args.candidate_manifest.resolve()), 'candidate_sha256': args.candidate_sha256,
             'mount': mount, 'uname': list(os.uname()), 'cpuinfo': Path('/proc/cpuinfo').read_text(),
             'minimum_free_bytes': args.minimum_free_bytes, 'timeout_seconds': args.timeout_seconds})
        state = {'state': 'RUNNING', 'results': {}}
        save(args.out / 'status.json', state)
        try:
            for role in args.order.split(','):
                require(not competitors(), f'competing workload before {role}: {competitors()}')
                verify_selected(args)
                require(shutil.disk_usage(args.db_parent).free >= args.minimum_free_bytes, 'insufficient free space for full lifecycle')
                database = args.db_parent / f'range-move-{args.out.name}-{role}'
                require(not database.exists(), 'arm DB root already exists')
                state['active_arm'] = role
                save(args.out / 'status.json', state)
                state['results'][role] = run_arm(arms[role], args, args.out / role, database)
                save(args.out / 'status.json', state)
            state.update(state='COMPLETE', completed_utc=utc(), active_arm=None,
                         verdict='Measurements verified; performance interpretation requires review.')
        except BaseException as error:
            state.update(state='FAILED', error=str(error), completed_utc=utc())
            raise
        finally:
            save(args.out / 'status.json', state)


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise KeyboardInterrupt(f'interrupted by signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
