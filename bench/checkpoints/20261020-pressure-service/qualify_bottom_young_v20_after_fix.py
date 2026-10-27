#!/usr/bin/env python3
"""Qualify bottom sibling growth after the unchanged v19 benchmark exits."""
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
P = R / 'bottom-young-v20'
B = Path('/mnt/ebs-archive/axiom-durability-build')
S = Path('/mnt/ebs-archive/axiom-durability-sanitizer')
E = Path('/mnt/ebs-archive/axiom-durability-workload')
state = {'state': 'WAITING_FOR_V19', 'pid': os.getpid(), 'steps': []}
env = os.environ.copy()
temp = R / 'correctness-v20-tmp'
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
        previous = json.loads((R / 'relational-durable-v19/run-status.json').read_text())
        if previous['state'] != 'PASS':
            stop = json.loads((R / 'relational-durable-v19/stop-receipt.json').read_text())
            assert stop['state'] == 'STOPPED_INCOMPLETE' and stop['consumed'] is True, stop
            assert stop['controller_pid'] == 1132215 and stop['native_pid'] == 1132230, stop
            assert stop['stop_helper_returncode'] == 0, stop
        assert not Path('/proc/1132230').exists(), 'v19 native still present'
        manifest = json.loads((P / 'source-manifest.json').read_text())
        for path, hashes in manifest.items():
            assert hashlib.sha256((W / path).read_bytes()).hexdigest() == hashes['after'], path
        assert 'small bottom sibling has no growth path' in (P / 'regression-on-v19.log').read_text()
        state['state'] = 'QUALIFYING'
        state['previous_engine_proof'] = str(P / 'qualification-attempt-2-ebs/qualification-status.json')
        state['test_environment_correction'] = str(P / 'snapshot-storage-check.json')
        state['engine_correction'] = 'Drain detects required near-full growth before the scheduler claims it.'
        state['previous_run_scope'] = 'v19 user-stopped incomplete; no completed benchmark score.'
        save()
        run('diff-check', ['git', 'diff', '--check'], cwd=W)

        release_targets = ['test_rolling_sizing', 'test_rolling_bottom',
            'test_rolling_resident_fold', 'test_scan_fold_policy', 'test_preterminal_fold',
            'test_grouped_scan_fold', 'test_upper_cohort_fusion', 'test_database_pool',
            'test_database_write_stalls', 'test_database_snapshots', 'test_transactions',
            'test_wal_durability', 'test_wal_flush_coverage', 'test_scan_fold_accounting']
        run('build-release', ['cmake', '--build', str(B), '-j4', '--target'] + release_targets)
        regex = ('^(rolling_sizing(_crash)?|rolling_bottom(_no_carry|_pool|_sibling_growth|_sibling_crash)?'
                 '|rolling_resident_fold|scan_fold_policy|preterminal_fold|compaction_admission'
                 '|grouped_scan_fold|grouped_scan_promotion|sibling_scan_fold|close_optional_compaction'
                 '|upper_cohort_fusion|exact_cohort_carry|database_write_stalls(_coalesced|_fused)?'
                 '|database_snapshots(_streaming)?|transactions(_streaming)?'
                 '|wal_durability|wal_flush_coverage|scan_fold_accounting)$')
        run('release-gates', ['ctest', '--output-on-failure', '-j4', '-R', regex],
            expected_text='100% tests passed, 0 tests failed')
        run('build-sanitizer', ['cmake', '--build', str(S), '-j4', '--target',
            'test_rolling_sizing', 'test_database_write_stalls', 'test_transactions',
            'test_wal_durability'], cwd=S)
        regex = ('^(rolling_bottom_sibling_(growth|crash)|rolling_sizing'
                 '|database_write_stalls(_coalesced|_fused)?|transactions(_streaming)?|wal_durability)$')
        run('sanitizer-gates', ['ctest', '--output-on-failure', '-j4', '-R', regex], cwd=S,
            expected_text='100% tests passed, 0 tests failed',
            extra_env={'ASAN_OPTIONS': 'detect_leaks=1:abort_on_error=1',
                       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
        run('build-workload', ['cmake', '--build', str(E), '-j4', '--target',
            'axiom-relational-mixed'], cwd=E)
        state['state'] = 'PASS'
        state['scope'] = 'Affected correctness/recovery only; representative throughput unverified.'
        save()
    except BaseException as error:
        state['state'] = 'FAILED'
        state['error'] = repr(error)
        save()
        raise
