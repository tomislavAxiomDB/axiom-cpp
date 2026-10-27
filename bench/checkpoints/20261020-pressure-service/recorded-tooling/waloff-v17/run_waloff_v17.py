#!/usr/bin/env python3
"""Run the requested remaining E/F WAL-off runs after corrected D recovery, preserving each predecessor."""
import json
import os
from pathlib import Path
import subprocess
import waloff_v17_common as common

R = Path(__file__).resolve().parent
path = R / 'waloff-v17-status.json'
assert not path.exists(), 'Controller already recorded; do not relaunch.'
state = dict(state='PREPARING', pid=os.getpid(), stages={}, completed=[], order=list('EF'), stop_authorization=None)


def save():
    state['updated_utc'] = common.utc()
    temp = path.with_suffix('.tmp')
    temp.write_text(json.dumps(state, indent=2) + '\n')
    temp.replace(path)


save()
try:
    common.check_plan()
    for letter in 'ef':
        previous = common.check_predecessor(letter)
        state.update(state='RUNNING_' + letter.upper(), current=letter.upper())
        stage = dict(started_utc=common.utc(), predecessor=previous,
                     argv=['python3', '-B', str(R / f'launch_waloff_{letter}_v17.py')])
        state['stages'][letter.upper()] = stage
        save()
        with (R / f'waloff-v17/{letter}.log').open('w') as log:
            process = subprocess.Popen(stage['argv'], stdout=log, stderr=subprocess.STDOUT)
            stage['pid'] = process.pid
            save()
            stage['returncode'] = process.wait()
        stage['finished_utc'] = common.utc()
        save()
        assert stage['returncode'] == 0, stage
        assert common.read(f'completion-kv-waloff-{letter}-v17.json')['state'] == letter.upper() + '_VALIDATED_AND_ARCHIVED'
        state['completed'].append(letter.upper())
        save()
        print(letter.upper(), 'COMPLETE_VALIDATED_ARCHIVED', flush=True)
    state.update(state='WALOFF_COMPLETE_AWAITING_REVIEW', finished_utc=common.utc())
    save()
except BaseException as error:
    state.update(state='FAILED', error=repr(error), finished_utc=common.utc())
    save()
    raise
