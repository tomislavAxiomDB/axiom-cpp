#!/usr/bin/env python3
"""Retire only the two exact childless, unstarted native-build waiters.

This never targets a benchmark, native build/test, replacement queue or database.
It is part of re-staging successor gates after the authorized E-stop/F continuation.
"""
import argparse
import json
import pathlib
import subprocess
import time

TARGETS = (
    ('/home/ubuntu/axiom-wt-build-queue.20260920.YxufNESS',
     'axiom-ycsb-wt-build-queue-20260920-yxufness.service', 3975940, '35402022',
     'WAITING_FOR_SPLINTER_5G_COMPLETION'),
    ('/home/ubuntu/axiom-lean-build-queue.20260920.9faEnEpC',
     'axiom-ycsb-lean-build-queue-20260920-9faenepc.service', 3980072, '35485905',
     'WAITING_FOR_SPLINTER_AND_WT_GATES'),
)


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def live(unit):
    output = subprocess.check_output(['systemctl', '--user', 'show', unit,
        '-p', 'ActiveState', '-p', 'MainPID'], text=True)
    return dict(line.split('=', 1) for line in output.splitlines())


def verify(target):
    name, unit, pid, ticks, state = target
    root = pathlib.Path(name)
    status = json.loads((root / 'queue-status.json').read_text())
    plan = json.loads((root / 'queue.json').read_text())
    proc = pathlib.Path('/proc', str(pid))
    require(status.get('unit') == unit and status.get('pid') == pid
            and status.get('start_ticks') == ticks and status.get('state') == state,
            'not the exact waiting queue')
    require(proc.joinpath('stat').read_text().split(') ', 1)[1].split()[19] == ticks
            and not proc.joinpath('task', str(pid), 'children').read_text().strip(),
            'PID changed or queue has a child')
    require(live(unit) == {'ActiveState': 'active', 'MainPID': str(pid)}, 'live identity mismatch')
    require(plan.get('unit') == unit and status.get('result_root') == plan['result_root']
            and not any(pathlib.Path(plan['result_root']).iterdir())
            and not (root / 'build-driver.log').exists(), 'build already began')
    require(not (root / 'retirement.json').exists(), 'already retired')
    subprocess.run(['sha256sum', '--check', '--quiet', 'queue-inputs.sha256'], cwd=root, check=True)
    return root, status


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute', action='store_true')
    args = parser.parse_args()
    # The old queues can never become ready under their immutable all-PASS gate.
    previous = json.loads(pathlib.Path(
        '/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM/campaign-status.json').read_text())
    require(previous.get('state') == 'HALTED' and previous.get('active_arm') == 'E'
            and previous.get('controller_pid') == 3987638, 'old prerequisite changed')
    for target in TARGETS:
        verify(target)
    if not args.execute:
        print('Both exact native waiters are childless/unstarted; no process stopped.')
        return
    for target in TARGETS:
        root, before = verify(target)
        unit, pid = target[1], target[2]
        subprocess.run(['systemctl', '--user', 'stop', unit], check=True, timeout=15)
        require(live(unit) == {'ActiveState': 'inactive', 'MainPID': '0'}
                and not pathlib.Path('/proc', str(pid)).exists(), 'waiter did not exit')
        require(not any(pathlib.Path(before['result_root']).iterdir()), 'unexpected build output')
        report = {'state': 'RETIRED_UNSTARTED_WAITER', 'retired_utc':
                  time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), 'previous': before,
                  'reason': 'Superseded prerequisite after explicit E stop and F continuation',
                  'benchmark_or_build_stopped': False, 'inputs_preserved': True}
        with (root / 'retirement.json').open('x') as out:
            json.dump(report, out, indent=2)
            out.write('\n')
        print(json.dumps(report), flush=True)


if __name__ == '__main__':
    main()
