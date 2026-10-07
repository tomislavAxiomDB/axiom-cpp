#!/usr/bin/env python3
"""Build/export a snapshot driver and qualify full and sampled fixed model cases."""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO = Path('/home/ubuntu/axiom-semantics-first')
BUILD = Path('/mnt/nvme1/axiom-workloads-build')


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine', choices=('axiom', 'rocksdb'), default='axiom')
    args = parser.parse_args()
    target = args.engine + '-snapshot-reads'
    root = Path(tempfile.mkdtemp(prefix=args.engine + '-snapshot-workload-qual.20261006.', dir='/mnt/nvme1'))
    print(root, flush=True)
    state = {'state': 'RUNNING', 'started_utc': utc(), 'pid': os.getpid(), 'steps': []}

    def save():
        (root / 'status.json').write_text(json.dumps(state, indent=2) + '\n')

    def run(label, command):
        step = {'label': label, 'command': list(map(str, command)), 'started_utc': utc()}
        state['steps'].append(step)
        with (root / (label + '.log')).open('x') as log:
            process = subprocess.Popen(command, cwd=REPO, stdout=log, stderr=subprocess.STDOUT)
            step.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat')
                        .read_text().rsplit(')', 1)[1].split()[19])
            save()
            step['returncode'] = process.wait()
        step['finished_utc'] = utc()
        save()
        if step['returncode']:
            raise RuntimeError(f'{label} failed: {step["returncode"]}')

    save()
    try:
        with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            names = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others',
                '--exclude-standard', 'include', 'src', 'tests', 'lib', 'CMakeLists.txt',
                'bench/workloads'], cwd=REPO).split(b'\0')
            sources = {}
            for raw in sorted(set(names)):
                if not raw:
                    continue
                name = raw.decode()
                path = REPO / name
                if not path.is_file():
                    continue
                sources[name] = digest(path)
                source_copy = root / 'source' / name
                source_copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, source_copy)
            run('configure', ['cmake', '-S', REPO / 'bench/workloads', '-B', BUILD,
                '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON', '-DAXIOM_USE_JEMALLOC=OFF'])
            run('build', ['cmake', '--build', BUILD, '--parallel', '8', '--target', target])
            shutil.copy2(BUILD / 'CMakeCache.txt', root / 'CMakeCache.txt')
            shutil.copy2(BUILD / 'compile_commands.json', root / 'compile_commands.json')
            for path in ((BUILD / 'CMakeFiles/axiom-snapshot-reads.dir/flags.make',
                          BUILD / 'engine/CMakeFiles/axiom_core.dir/flags.make') if args.engine == 'axiom' else ()):
                if '-DAXIOM_INSTRUMENT=0' not in path.read_text():
                    raise RuntimeError(f'instrumented workload/engine flags: {path}')
            if any(digest(REPO / name) != expected for name, expected in sources.items()):
                raise RuntimeError('source changed during workload build')
            shutil.copy2(BUILD / target, root / target)
            for name in ('flags.make', 'link.txt'):
                shutil.copy2(BUILD / f'CMakeFiles/{target}.dir' / name, root / name)
            (root / 'dynamic-libraries.txt').write_text(subprocess.check_output(['ldd', root / target], text=True))
            for name in ('run_snapshot_cases.py', 'validate_snapshot_reads.py', 'run_batch_cases.py',
                         'validate_batch_write.py', 'measure_snapshot.py', 'snapshot_profile.py',
                         'snapshot_production_profile.json', 'test_snapshot_profile.py', 'snapshot_raw_lifecycle.py'):
                shutil.copy2(REPO / 'bench/workloads' / name, root / name)
            shutil.copy2(REPO / 'bench/fiocal.sh', root / 'fiocal.sh')
            manifest = {'engine': args.engine, 'binary_sha256': digest(root / target), 'sources': sources,
                        'production_profile_sha256': digest(root / 'snapshot_production_profile.json'),
                        'base_commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'],
                                                              cwd=REPO, text=True).strip(),
                        'engine_timing_instrumentation': False, 'performance_claim': False}
            if args.engine == 'axiom':
                manifest['core_library_sha256'] = digest(BUILD / 'engine/libaxiom_core.a')
            else:
                import shlex
                libraries = [Path(word) for word in shlex.split((root / 'link.txt').read_text())
                             if word.endswith('.a') and Path(word).is_file()]
                manifest['static_libraries'] = {str(path): digest(path) for path in libraries}
                if not any(path.name == 'librocksdb.a' for path in libraries):
                    raise RuntimeError('RocksDB library provenance missing')
            (root / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
            run('configuration-regression', [sys.executable, root / 'test_snapshot_profile.py', '--binary', root / target])
            run('qualification', [sys.executable, root / 'run_snapshot_cases.py', root, 'qualify', '--engine', args.engine])
            state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='FAILED', failure=str(error))
        raise
    finally:
        state['finished_utc'] = utc()
        save()


if __name__ == '__main__':
    main()
