#!/usr/bin/env python3
"""Apply and qualify the prepared fix only after the authorized synchronous Rocks comparison exits."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import time

R = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service')
P = R / 'barrier-coalesce-v21'
B = Path('/mnt/ebs-archive/axiom-durability-build')
S = Path('/mnt/ebs-archive/axiom-durability-sanitizer')
E = Path('/mnt/ebs-archive/axiom-durability-workload')
state = {'state': 'WAITING_FOR_ROCKS_FINALIZATION', 'pid': os.getpid(), 'steps': []}
env = os.environ.copy()
temp = R / 'correctness-v21-tmp'
temp.mkdir(exist_ok=True)
env['TMPDIR'] = str(temp)

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (P / 'qualification-status.json').write_text(json.dumps(state, indent=2) + '\n')

def run(name, argv, cwd=B, success=0, expected_text=None, extra_env=None):
    state['current'] = name
    save()
    began = time.monotonic()
    with (P / (name + '.log')).open('w') as log:
        result = subprocess.run(argv, cwd=cwd, env=env | (extra_env or {}),
                                stdout=log, stderr=subprocess.STDOUT)
    step = {'name': name, 'argv': argv, 'returncode': result.returncode,
            'seconds': time.monotonic() - began}
    state['steps'].append(step)
    save()
    assert result.returncode == success, step
    if expected_text:
        assert expected_text in (P / (name + '.log')).read_text(), 'missing expected evidence'

save()
with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX)
    try:
        status = json.loads((R / 'rocks-durable-tx/run-status.json').read_text())
        assert status['state'] == 'FAILED' and status['native_pid'] == 1235304
        assert status['native_start_ticks'] == 303928588 and status['error'] == "PermissionError(13, 'Permission denied')"
        assert not Path('/proc/1235304').exists(), 'Rocks native still present'
        service = subprocess.check_output(['systemctl','--user','show',status['unit'],
            '-p','MainPID','-p','ActiveState','-p','ExecMainStatus'],text=True)
        assert 'MainPID=0' in service and 'ActiveState=failed' in service and 'ExecMainStatus=1' in service
        packet = R/'rocks-durable-tx'
        assessment = json.loads((packet/'completion-assessment.json').read_text())
        assert assessment['state'] == 'VALIDATED_NATIVE_OUTPUT_EXIT_STATUS_UNKNOWN'
        assert assessment['validator'] == assessment['calibration'] == assessment['native_completion_event'] == 'PASS'
        assert assessment['native_exit_status'] is None and assessment['allows_independent_axiom_work'] is True
        finalizer = json.loads((packet/'completion-finalizer-status.json').read_text())
        assert finalizer['state'] == 'COMPLETE_WITH_RECORDED_OBSERVER_GAP'
        receipt = json.loads((packet/'archive.json').read_text())
        assert receipt['state'] == 'VERIFIED' and receipt['run_state'] == assessment['state']
        assert hashlib.sha256(Path(receipt['archive']).read_bytes()).hexdigest() == receipt['sha256']
        state['rocks_comparison'] = assessment
        state['predecessor_observation'] = 'Native completed all checks; original controller FAILED and native exit status remains unknown. Independent Axiom work does not require relabeling that result.'
        manifest = json.loads((P / 'source-manifest.json').read_text())
        for path, hashes in manifest.items():
            assert hashlib.sha256((W / path).read_bytes()).hexdigest() == hashes['before'], path
        state['state'] = 'QUALIFYING'
        save()

        # Compile only the new regression test against the previous engine.
        # This must fail at the dependency being fixed, before applying the fix.
        flags = dict(re.findall(r'^(CXX_\w+) = (.*)$',
                     (B / 'CMakeFiles/test_wal_durability.dir/flags.make').read_text(), re.M))
        obj = P / 'regression-v20.o'
        run('compile-regression-v20', ['/usr/bin/c++'] +
            shlex.split(flags['CXX_DEFINES'] + ' ' + flags['CXX_INCLUDES'] + ' ' + flags['CXX_FLAGS']) +
            ['-c', str(P / 'next/tests/test_wal_durability.cpp'), '-o', str(obj)])
        link = shlex.split((B / 'CMakeFiles/test_wal_durability.dir/link.txt').read_text())
        link = [str(obj) if x == 'CMakeFiles/test_wal_durability.dir/tests/test_wal_durability.cpp.o'
                else x for x in link if not x.startswith('-Wl,--dependency-file=')]
        link[link.index('-o') + 1] = str(P / 'regression-v20')
        run('link-regression-v20', link)
        run('regression-on-v20', [str(P / 'regression-v20')], success=1,
            expected_text='pending barrier excluded later WAL data from submission or completion')
        run('patch-check', ['git', 'apply', '--check', str(P / 'pending.patch')], cwd=W)
        run('patch-apply', ['git', 'apply', str(P / 'pending.patch')], cwd=W)
        run('diff-check', ['git', 'diff', '--check'], cwd=W)

        release_targets = ['test_wal_durability', 'test_wal_flush_coverage',
            'test_wal_async_sync', 'test_wal_serialization', 'test_wal_pipeline_handoff',
            'test_wal_write_pipeline', 'test_transactions', 'test_database_batch',
            'test_database_write_stalls', 'test_database_merge']
        run('build-release', ['cmake', '--build', str(B), '-j4', '--target'] + release_targets)
        regex = '^(wal_durability|wal_flush_coverage|wal_async_sync(_pool)?|wal_serialization(_pool)?|wal_pipeline_handoff|wal_write_pipeline|transactions(_streaming)?|database_batch(_keyshard|_coalesced|_fused)?|database_write_stalls(_coalesced|_fused)?|database_merge(_streaming)?)$'
        run('release-gates', ['ctest', '--output-on-failure', '-j4', '-R', regex],
            expected_text='100% tests passed, 0 tests failed out of 19')
        run('build-sanitizer', ['cmake', '--build', str(S), '-j4', '--target',
            'test_wal_durability', 'test_transactions', 'test_database_batch', 'test_database_write_stalls'], cwd=S)
        regex = '^(wal_durability|transactions(_streaming)?|database_batch(_keyshard|_coalesced|_fused)?|database_write_stalls(_coalesced|_fused)?)$'
        run('sanitizer-gates', ['ctest', '--output-on-failure', '-j4', '-R', regex], cwd=S,
            expected_text='100% tests passed, 0 tests failed out of 10',
            extra_env={'ASAN_OPTIONS': 'detect_leaks=1:abort_on_error=1',
                       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
        run('build-workload', ['cmake', '--build', str(E), '-j4', '--target', 'axiom-relational-mixed'], cwd=E)
        state['release'] = '19/19 PASS'
        state['asan_ubsan'] = '10/10 PASS'
        state['state'] = 'PASS'
        state['scope'] = 'Engine dependency/recovery correctness only; representative performance remains unverified.'
        save()
    except BaseException as error:
        state['state'] = 'FAILED'
        state['error'] = repr(error)
        save()
        raise
