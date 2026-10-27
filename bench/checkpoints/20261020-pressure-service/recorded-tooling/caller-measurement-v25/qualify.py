#!/usr/bin/env python3
"""Apply the reviewed caller-accounting change after E, then qualify it."""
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
from validate_caller_measurement_v25_plan import validate_predecessor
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
        validate_predecessor()
        decision = json.loads((P/'decision.json').read_text())
        for name, expected in decision['before_sha256'].items():
            assert hashlib.sha256((W/name).read_bytes()).hexdigest()==expected, name
        for name in decision['before_sha256']:
            shutil.copy2(P/'candidate-files'/name, W/name)
        state['applied_files'] = list(decision['before_sha256'])
        save()
        run('diff-check',['git','diff','--check'],W)
        targets = ['test_caller_slack','test_optional_compaction_io','test_io_scheduler_pressure',
                   'test_database_write_stalls','test_transactions','test_wal_durability']
        run('build-release',['cmake','--build',B,'-j4','--target',*targets])
        # CallerSlack checks both measured and count-only modes. Engine checks
        # exercise the pressure mode used by the representative runs.
        regex = '^(caller_slack|optional_compaction_io|io_scheduler_pressure|database_write_stalls.*|transactions.*|wal_durability)$'
        run('release-gates',['ctest','--output-on-failure','-j4','-R',regex],
            extra={'AXIOM_IO_SCHED_MODE':'pressure'})
        run('build-sanitizer',['cmake','--build',S,'-j4','--target',*targets],S)
        run('sanitizer-gates',['ctest','--output-on-failure','-j4','-R',regex],S,
            {'AXIOM_IO_SCHED_MODE':'pressure','ASAN_OPTIONS':'detect_leaks=1:abort_on_error=1',
             'UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1'})
        state.update(state='PASS', scope='Correctness only. A, E and synchronous TX performance remain unverified.')
        save()
    except BaseException as error:
        state.update(state='FAILED',error=repr(error));save();raise
