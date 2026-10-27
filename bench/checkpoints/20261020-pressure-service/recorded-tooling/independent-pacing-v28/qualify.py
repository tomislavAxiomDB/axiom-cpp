#!/usr/bin/env python3
"""Apply and qualify independent per-writer pacing refills."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

P = Path(__file__).resolve().parent
R = P.parent
W = Path('/home/ubuntu/axiom-pressure-service')
B = Path('/mnt/ebs-archive/axiom-durability-build')
S = Path('/mnt/ebs-archive/axiom-durability-sanitizer')
sys.path.insert(0, str(R))

state = {'state':'QUALIFYING', 'pid':os.getpid(), 'steps':[]}
environment = os.environ.copy()
environment['TMPDIR'] = str(P/'tmp')
(P/'tmp').mkdir(exist_ok=True)

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    path = P/'qualification-status.json'
    path.with_suffix('.tmp').write_text(json.dumps(state,indent=2)+'\n')
    path.with_suffix('.tmp').replace(path)

def run(name, argv, cwd=B, extra=None):
    state['current'] = name
    save()
    start = time.monotonic()
    with (P/(name+'.log')).open('w') as log:
        q = subprocess.run(list(map(str,argv)), cwd=cwd, env=environment | (extra or {}),
                           stdout=log, stderr=subprocess.STDOUT)
    state['steps'].append({'name':name,'argv':list(map(str,argv)),
                           'returncode':q.returncode,'seconds':time.monotonic()-start})
    save()
    if q.returncode:
        raise RuntimeError(name+' failed; see '+str(P/(name+'.log')))

with open('/mnt/nvme1/.axiom-benchmark.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        completed = json.loads((R/'ycsb-compaction-buffer-reuse-v27/a5b/run-status.json').read_text())
        assert completed['state'] == 'PASS' and completed['permission_restore'] == 'PASS'
        assert subprocess.check_output(['systemctl','--user','show',completed['unit'],'-p','MainPID','--value'],text=True).strip() == '0'
        assert json.loads((P/'standalone-status.json').read_text())['state'] == 'PASS'
        manifest = json.loads((R/'source-v27-manifest.json').read_text())
        for name, expected in manifest['files'].items():
            if name.startswith(('src/', 'include/', 'tests/')) or name == 'CMakeLists.txt':
                assert hashlib.sha256((W/name).read_bytes()).hexdigest() == expected, 'source drift: '+name
        for name in ('include/batched_write_pacer.h','tests/test_batched_write_pacer.cpp'):
            shutil.copy2(P/'prepared'/name,W/name)
        run('diff-check',['git','diff','--check'],W)
        targets = ['test_compaction_versions','test_sorted_run_reader_view',
                   'test_compaction_reader_lifetime','test_compaction_filter',
                   'test_database_merge','test_database_snapshots','test_flush_version_groups',
                   'test_flush_compaction_handoff','test_manual_compaction',
                   'test_transactions','test_wal_durability','test_batched_write_pacer',
                   'test_write_pace_sleep','test_database_write_stalls',
                   'test_io_scheduler_pressure','test_optional_compaction_io']
        run('regenerate-release',['cmake','-S',W,'-B',B],B)
        run('build-release',['cmake','--build',B,'-j4','--target',*targets])
        # Preserve existing correctness checks; exercise pressured write admission as well.
        regex = '^(compaction_versions|sorted_run_reader_view|compaction_reader_lifetime|compaction_filter|database_merge|database_snapshots|flush_version_groups|flush_compaction_handoff|manual_compaction|transactions.*|wal_durability|batched_write_pacer|write_pace_sleep|database_write_stalls.*|io_scheduler_pressure|optional_compaction_io)$'
        run('release-gates',['ctest','--output-on-failure','-j4','-R',regex],
            extra={'AXIOM_IO_SCHED_MODE':'pressure'})
        run('regenerate-sanitizer',['cmake','-S',W,'-B',S],S)
        run('build-sanitizer',['cmake','--build',S,'-j4','--target',*targets],S)
        run('sanitizer-gates',['ctest','--output-on-failure','-j4','-R',regex],S,
            {'AXIOM_IO_SCHED_MODE':'pressure','ASAN_OPTIONS':'detect_leaks=1:abort_on_error=1',
             'UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1'})
        state.update(state='PASS', scope='Correctness only. A, E and synchronous TX performance remain unverified.')
        save()
    except BaseException as error:
        state.update(state='FAILED',error=repr(error));save();raise
