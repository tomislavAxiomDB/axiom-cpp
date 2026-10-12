#!/usr/bin/env python3
"""Build/export the uninstrumented range driver and run four fixed model cases."""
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
    root = Path(tempfile.mkdtemp(prefix='axiom-range-workload-qual.20261006.', dir='/mnt/nvme1'))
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
                target = root / 'source' / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, target)
            run('configure', ['cmake', '-S', REPO / 'bench/workloads', '-B', BUILD,
                '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                *[f'-DFETCHCONTENT_SOURCE_DIR_{name.upper()}=/home/ubuntu/axiom-cpp/build/_deps/{name}-src'
                  for name in ('xxhash', 'abseil', 'zstd', 'nlohmann_json')]])
            run('build', ['cmake', '--build', BUILD, '--parallel', '24', '--target', 'axiom-range-delete'])
            for path in (BUILD / 'CMakeFiles/axiom-range-delete.dir/flags.make',
                         BUILD / 'engine/CMakeFiles/axiom_core.dir/flags.make'):
                if '-DAXIOM_INSTRUMENT=0' not in path.read_text():
                    raise RuntimeError(f'instrumented workload/engine flags: {path}')
            if any(digest(REPO / name) != expected for name, expected in sources.items()):
                raise RuntimeError('source changed during workload build')
            shutil.copy2(BUILD / 'axiom-range-delete', root / 'axiom-range-delete')
            for name in ('run_range_cases.py', 'validate_range_delete.py', 'run_batch_cases.py',
                         'validate_batch_write.py', 'measure_range.py'):
                shutil.copy2(REPO / 'bench/workloads' / name, root / name)
            shutil.copy2(REPO / 'bench/fiocal.sh', root / 'fiocal.sh')
            manifest = {'binary_sha256': digest(root / 'axiom-range-delete'), 'sources': sources,
                        'base_commit': subprocess.check_output(['git', 'rev-parse', 'HEAD'],
                                                              cwd=REPO, text=True).strip(),
                        'core_library_sha256': digest(BUILD / 'engine/libaxiom_core.a'),
                        'engine_timing_instrumentation': False, 'performance_claim': False}
            (root / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
            run('qualification', [sys.executable, root / 'run_range_cases.py', root, 'qualify'])
            state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='FAILED', failure=str(error))
        raise
    finally:
        state['finished_utc'] = utc()
        save()


if __name__ == '__main__':
    main()
