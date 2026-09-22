#!/usr/bin/env python3
"""Exact authorized F continuation; E remains failed, never a successful score."""
import importlib.util
import json
import pathlib
import subprocess

ROOT = pathlib.Path('/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM/f-continuation')
UNIT = 'axiom-ycsb-splinter-5g-f-continuation-20260921-zrzhi2FM.service'
PID = 4064537
TICKS = '37351252'


def ready(original, observer, unit, pid_present):
    if not (original.get('state') == 'HALTED' and original.get('active_arm') == 'E'
            and original.get('controller_pid') == 3987638
            and set(original.get('completed', {})) == set('ABCD')):
        raise RuntimeError('not the authorized original E failure')
    if not (observer.get('unit') == UNIT and observer.get('pid') == PID
            and observer.get('start_ticks') == TICKS and observer.get('failed_arm') == 'E'):
        raise RuntimeError('F continuation observer identity changed')
    if observer.get('state') == 'FAILED':
        raise RuntimeError('F continuation failed; inspect before any new build')
    return (observer.get('state') == 'COMPLETE_WITH_FAILED_E'
            and unit == {'ActiveState': 'inactive', 'MainPID': '0'} and not pid_present)


def is_ready(original):
    observer = json.loads((ROOT / 'status.json').read_text())
    unit = None
    if observer.get('state') == 'COMPLETE_WITH_FAILED_E':
        output = subprocess.check_output(['systemctl', '--user', 'show', UNIT,
            '-p', 'ActiveState', '-p', 'MainPID'], text=True)
        unit = dict(line.split('=', 1) for line in output.splitlines())
    return ready(original, observer, unit, pathlib.Path('/proc', str(PID)).exists())


def check_complete(original):
    if not is_ready(original):
        raise RuntimeError('authorized F continuation is still active/incomplete')
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=ROOT, check=True)
    spec = importlib.util.spec_from_file_location('exact_f_continuation', ROOT / 'finalize_f_continuation.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.check_complete()
