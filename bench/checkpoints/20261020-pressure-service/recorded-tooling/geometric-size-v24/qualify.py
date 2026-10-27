#!/usr/bin/env python3
import datetime
import fcntl
import json
import os
from pathlib import Path
import subprocess
import time

P = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service')
B = Path('/mnt/ebs-archive/axiom-durability-build')
S = Path('/mnt/ebs-archive/axiom-durability-sanitizer')
state = dict(state='QUALIFYING', pid=os.getpid(), steps=[])
environment = os.environ.copy()
environment['TMPDIR'] = str(P/'tmp')
(P/'tmp').mkdir(exist_ok=True)


def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    temporary = P/'qualification-status.json.tmp'
    temporary.write_text(json.dumps(state, indent=2)+'\n')
    temporary.replace(P/'qualification-status.json')


def run(name, argv, cwd=B, extra=None):
    state['current'] = name
    save()
    began = time.monotonic()
    with (P/(name+'.log')).open('w') as log:
        result = subprocess.run(argv, cwd=cwd, env=environment | (extra or {}),
                                stdout=log, stderr=subprocess.STDOUT)
    state['steps'].append(dict(name=name, argv=argv, returncode=result.returncode,
                              seconds=time.monotonic()-began))
    save()
    if result.returncode:
        raise RuntimeError(name+' failed; inspect '+str(P/(name+'.log')))


with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        control = json.loads((P.parent/'september-control/a5b/run-status.json').read_text())
        assert control['state'] == 'FAILED' and control['error'] == "InterruptedError('tracked service received signal 15')"
        assert json.loads((P.parent/'september-control/a5b/completion.json').read_text())['state'] == 'MEASURED_PASS_REOPEN_SKIPPED'
        assert json.loads((P.parent/'september-control/a5b/cleanup-final.json').read_text())['state'] == 'PASS'
        run('verify-old-policy', ['python3', str(P/'verify_old_policy.py')], P)
        assert json.loads((P/'old-core-regression.json').read_text())['state'] == 'EXPECTED_REGRESSION_REPRODUCED'
        run('diff-check', ['git','diff','--check'], W)
        targets = ['test_rolling_sizing', 'test_scan_fold_policy', 'test_rolling_bottom',
                   'test_rolling_resident_fold', 'test_grouped_scan_fold',
                   'test_preterminal_fold', 'test_preterminal_fold_policy',
                   'test_scan_fold_accounting', 'test_database_write_stalls',
                   'test_database_merge', 'test_transactions']
        run('build-release', ['cmake','--build',str(B),'-j4','--target']+targets)
        run('new-regression', ['ctest','--output-on-failure','-R','^rolling_size_distance$'])
        regex = '^(rolling_bottom(_no_carry)?|rolling_resident_fold|rolling_sizing(_crash)?|rolling_bottom_sibling_(growth|crash)|grouped_scan_.*|compaction_admission|preterminal_fold.*|scan_fold_(policy|accounting)|database_write_stalls.*|database_merge.*|transactions.*)$'
        run('release-gates', ['ctest','--output-on-failure','-j4','-R',regex])
        run('build-sanitizer', ['cmake','--build',str(S),'-j4','--target',
            'test_rolling_sizing','test_scan_fold_policy','test_rolling_resident_fold',
            'test_database_write_stalls','test_transactions'], S)
        regex = '^(rolling_size_distance|rolling_sizing_crash|rolling_bottom_sibling_(growth|crash)|rolling_resident_fold|scan_fold_policy|database_write_stalls.*|transactions.*)$'
        run('sanitizer-gates', ['ctest','--output-on-failure','-j4','-R',regex], S,
            {'ASAN_OPTIONS':'detect_leaks=1:abort_on_error=1',
             'UBSAN_OPTIONS':'halt_on_error=1:print_stacktrace=1'})
        state['state'] = 'PASS'
        state['scope'] = 'Correctness only; representative A5B must pass before E or TX.'
        save()
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        save()
        raise
