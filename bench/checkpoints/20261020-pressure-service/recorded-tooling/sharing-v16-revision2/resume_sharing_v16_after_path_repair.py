#!/usr/bin/env python3
"""Run the requested A-F sharing-only comparison, preserving each predecessor."""
import json
import os
from pathlib import Path
import subprocess
import sharing_v16_common as common

R = Path(__file__).resolve().parent
path = R / 'sharing-v16-status.json'
state = json.loads(path.read_text())
assert state['state'] == 'FAILED' and state['completed'] == ['A'] and state['current'] == 'B'
assert not state.get('resumed_after_path_repair')
state['failed_attempts'] = {'B': [state['stages'].pop('B')]}
state.update(state='PREPARING', pid=os.getpid(), resumed_after_path_repair=True, error=None, stop_authorization=None)
state.pop('finished_utc', None)


def save():
    state['updated_utc'] = common.utc()
    temp = path.with_suffix('.tmp')
    temp.write_text(json.dumps(state, indent=2) + '\n')
    temp.replace(path)


save()
try:
    common.check_plan()
    for letter in 'bcdef':
        previous = common.check_predecessor(letter)
        state.update(state='RUNNING_' + letter.upper(), current=letter.upper())
        stage = dict(started_utc=common.utc(), predecessor=previous,
                     argv=['python3', '-B', str(R / f'launch_sharing_{letter}_v16.py')])
        state['stages'][letter.upper()] = stage
        save()
        with (R / f'sharing-v16/{letter}.log').open('w') as log:
            process = subprocess.Popen(stage['argv'], stdout=log, stderr=subprocess.STDOUT)
            stage['pid'] = process.pid
            save()
            stage['returncode'] = process.wait()
        stage['finished_utc'] = common.utc()
        save()
        assert stage['returncode'] == 0, stage
        assert common.read(f'completion-kv-sharing-{letter}-v16.json')['state'] == letter.upper() + '_VALIDATED_AND_ARCHIVED'
        state['completed'].append(letter.upper())
        save()
        print(letter.upper(), 'COMPLETE_VALIDATED_ARCHIVED', flush=True)
    state.update(state='SHARING_COMPLETE_AWAITING_REVIEW', finished_utc=common.utc())
    save()
except BaseException as error:
    state.update(state='FAILED', error=repr(error), finished_utc=common.utc())
    save()
    raise
