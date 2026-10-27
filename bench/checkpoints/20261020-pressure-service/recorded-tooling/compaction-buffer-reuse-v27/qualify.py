#!/usr/bin/env python3
"""Apply reviewed buffer reuse and check ownership, memory and recovery."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

P = Path(__file__).resolve().parent
R = P.parent
W = Path('/home/ubuntu/axiom-pressure-service')
B = Path('/mnt/ebs-archive/axiom-durability-build')
S = Path('/mnt/ebs-archive/axiom-durability-sanitizer')
state = {'state': 'PREPARING', 'pid': os.getpid(), 'steps': []}
environment = os.environ.copy()
environment['TMPDIR'] = str(P / 'tmp')
(P / 'tmp').mkdir(exist_ok=True)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    path = P / 'qualification-status.json'
    path.with_suffix('.tmp').write_text(json.dumps(state, indent=2) + '\n')
    path.with_suffix('.tmp').replace(path)

def run(name, argv, cwd, extra=None):
    state['current'] = name
    save()
    started = time.monotonic()
    with (P / (name + '.log')).open('w') as log:
        result = subprocess.run(list(map(str, argv)), cwd=cwd,
            env=environment | (extra or {}), stdout=log, stderr=subprocess.STDOUT)
    state['steps'].append({'name': name, 'argv': list(map(str, argv)),
        'returncode': result.returncode, 'seconds': time.monotonic() - started})
    save()
    if result.returncode:
        raise RuntimeError(name + ' failed; original log retained')

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        stop = json.loads((R / 'slices-v26-a-stop-receipt.json').read_text())
        assert stop['state'] == 'STOPPED_BY_USER' and stop['both_processes_absent']
        assert (stop['controller_pid'], stop['native_pid']) == (2094560, 2094608)
        for pid in (2094560, 2094608):
            assert not Path('/proc', str(pid)).exists()
        assert subprocess.check_output(['systemctl', '--user', 'show', stop['unit'],
            '-p', 'MainPID', '--value'], text=True).strip() == '0'
        decision = json.loads((P / 'decision.json').read_text())
        manifest = json.loads((R / 'source-v26-manifest.json').read_text())
        for name, sha in manifest['files'].items():
            if name.startswith(('src/', 'include/', 'tests/')) or name == 'CMakeLists.txt':
                assert digest(W / name) == sha, 'unreviewed source drift: ' + name
        for name, sha in decision['base_sha256'].items():
            assert digest(W / name) == sha
        # Rechecked all sources before the first edit. The preserved v26
        # source/binary and interrupted measurements remain separate.
        for name in decision['base_sha256']:
            shutil.copy2(P / 'prepared' / name, W / name)
        state['state'] = 'QUALIFYING'
        run('diff-check', ['git', 'diff', '--check'], W)
        targets = ['test_async_page_writer', 'test_compaction_versions',
            'test_compaction_reader_lifetime', 'test_compaction_filter',
            'test_database_merge', 'test_database_snapshots',
            'test_manual_compaction', 'test_database_io_close',
            'test_bottom_epoch_crash_recovery', 'test_grouped_scan_fold']
        regex = ('^(async_page_writer|compaction_versions|compaction_reader_lifetime|'
            'compaction_filter(_streaming)?|database_merge|database_snapshots|'
            'manual_compaction(_streaming)?|'
            'database_io_close_compaction_(data|fragment)|'
            'database_close_compaction_(stream|fragment)|compaction_admission|'
            'bottom_epoch_crash_recovery|streaming_route(_finish)?_crash_recovery|'
            'rolling_(streaming|finish)_crash_recovery)$')
        for name, build in [('release', B), ('sanitizer', S)]:
            run('regenerate-' + name, ['cmake', '-S', W, '-B', build], build)
            run('build-' + name,
                ['cmake', '--build', build, '-j4', '--target', *targets], build)
            extra = {'AXIOM_IO_SCHED_MODE': 'pressure'}
            if name == 'sanitizer':
                extra.update(ASAN_OPTIONS='detect_leaks=1:abort_on_error=1',
                    UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
            run(name + '-gates', ['ctest', '--output-on-failure', '-j4', '-R', regex],
                build, extra)
        state.update(state='PASS', scope='Buffer reuse correctness only. '
            'Original-profile 5B load recovery is the next acceptance requirement.')
        save()
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        save()
        raise
