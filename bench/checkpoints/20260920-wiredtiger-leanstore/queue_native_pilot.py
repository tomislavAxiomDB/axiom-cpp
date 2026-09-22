#!/usr/bin/env python3
"""Wait for an exact prior native job to EXIT, not to pass, then exec a pilot.

No stop, retry, build, database access or weakening of the selected engine's
qualification. The pilot still acquires the shared benchmark exclusion lock.
"""
import json
import os
import pathlib
import subprocess
import sys
import time

from build_wiredtiger import require
from run_native_pilot import check_service, pilot_plan, stamp, ticks


def predecessor_idle(expected, status, unit, present):
    require(all(status.get(key) == expected[key] for key in ('unit', 'pid', 'start_ticks')),
            'native predecessor identity changed')
    return (unit.get('ActiveState') in ('inactive', 'failed')
            and unit.get('MainPID') == '0' and not present)


def main():
    root = pathlib.Path(__file__).resolve().parent
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=root, check=True)
    spec = json.loads((root / 'pilot.json').read_text())
    pilot_plan(spec)
    check_service(spec['unit'])
    prior = spec['previous_native_job']
    deadline = time.monotonic() + 3700
    identity = dict(pid=os.getpid(), start_ticks=ticks(os.getpid()), unit=spec['unit'],
                    started_utc=stamp(), predecessor=prior)
    while True:
        status = json.loads((pathlib.Path(prior['queue_root']) / 'queue-status.json').read_text())
        output = subprocess.check_output(['systemctl', '--user', 'show', prior['unit'],
                                         '-p', 'ActiveState', '-p', 'MainPID'], text=True)
        unit = dict(line.split('=', 1) for line in output.splitlines())
        present = pathlib.Path('/proc', str(prior['pid'])).exists()
        if present:
            require(ticks(prior['pid']) == prior['start_ticks'], 'native predecessor PID replaced')
        if predecessor_idle(prior, status, unit, present):
            break
        require(time.monotonic() < deadline, 'native slot wait exceeded bounded qualification deadline')
        row = dict(identity, state='WAITING_FOR_NATIVE_SLOT', updated_utc=stamp())
        (root / 'queue-status.json').write_text(json.dumps(row, indent=2) + '\n')
        print(json.dumps(row), flush=True)
        time.sleep(5)
    print('Exact previous native job exited; selected-engine pilot starts next.', flush=True)
    os.execv(sys.executable, [sys.executable, '-B', str(root / 'run_native_pilot.py'),
                             str(root), '--inside', '--execute'])


if __name__ == '__main__':
    main()
