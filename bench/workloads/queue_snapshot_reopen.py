#!/usr/bin/env python3
"""Wait for the exact comparison, then qualify and measure frozen recovery code."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import sys
import time

import qualify_snapshot_reopen as qualification
import run_snapshot_reopen as reopen
from run_batch_cases import save, utc
from snapshot_profile import check_service
from snapshot_raw_lifecycle import output, require


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--unit', required=True)
    parser.add_argument('--reuse-build', type=Path)
    args = parser.parse_args()
    root = args.root.resolve()
    inputs = root / 'inputs'
    require(Path(__file__).resolve().parents[2] == inputs, 'queue must use its frozen inputs')
    require(not (root / 'queue-status.json').exists(), 'queue already attempted')
    started = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    state = {'state': 'WAITING', 'started_utc': started, 'unit': args.unit,
             'service_pid': os.getpid(), 'baseline': str(reopen.BASELINE),
             'prior_unit': reopen.PRIOR_UNIT, 'prior_service_pid': 3002904,
             'candidate_packet': str(root / 'qualification/axiom')}

    def tracked(value):
        (root / 'tracked-service.status').write_text(
            f'state={value}\nunit={args.unit}\nservice_scope=user\nstarted_utc={started}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked recovery queue received signal {signum}')

    def verify_inputs():
        receipt = json.loads((root / 'input-receipt.json').read_text())
        for name, digest in receipt['sources'].items():
            path = inputs / name
            require(hashlib.sha256(path.read_bytes()).hexdigest() == digest,
                    'queued input changed: ' + name)

    def invoke(function, arguments):
        previous = sys.argv
        try:
            sys.argv = arguments
            function()
        finally:
            sys.argv = previous

    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    tracked('RUNNING')
    save(root / 'queue-status.json', state)
    try:
        check_service(args.unit)
        verify_inputs()
        while True:
            prior = json.loads((reopen.BASELINE / 'comparison.json').read_text())
            require(prior['unit'] == reopen.PRIOR_UNIT and prior['service_pid'] == 3002904 and
                    prior['started_utc'] == '2026-10-06T13:08:55Z', 'predecessor identity changed')
            require(prior['state'] in ('RUNNING', 'PASS'), 'comparison did not pass')
            active = output('systemctl', '--user', 'show', reopen.PRIOR_UNIT,
                            '-p', 'ActiveState', '--value')
            pid = output('systemctl', '--user', 'show', reopen.PRIOR_UNIT,
                         '-p', 'MainPID', '--value')
            if prior['state'] == 'PASS' and active == 'inactive' and pid == '0':
                break
            require(active in ('active', 'deactivating') and pid in ('3002904', '0'),
                    'comparison stopped or was replaced before completion')
            state['last_checked_utc'] = utc()
            save(root / 'queue-status.json', state)
            time.sleep(15)
        verify_inputs()
        state.update(state='QUALIFYING', qualification_started_utc=utc())
        save(root / 'queue-status.json', state)
        qualification_command = ['qualify_snapshot_reopen.py', '--output',
                                 str(root / 'qualification'), '--unit', args.unit]
        if args.reuse_build:
            qualification_command += ['--reuse-build', str(args.reuse_build.resolve())]
        invoke(qualification.main, qualification_command)
        require(json.loads((root / 'qualification/qualification-status.json').read_text())['state'] == 'PASS',
                'recovery qualification did not pass')
        state.update(state='REOPENING', reopen_started_utc=utc())
        save(root / 'queue-status.json', state)
        packet = root / 'qualification/axiom'
        require((packet / 'run_snapshot_reopen.py').read_bytes() ==
                (inputs / 'bench/workloads/run_snapshot_reopen.py').read_bytes(),
                'qualified runner differs from frozen queue input')
        invoke(reopen.main, ['run_snapshot_reopen.py', '--packet', str(packet), '--unit', args.unit])
        result = json.loads((packet / 'reopen-status.json').read_text())
        require(result['state'] == 'PASS', 'candidate reopen did not pass')
        state.update(state='PASS', reopen_seconds=result['reopen_seconds'], speedup=result['speedup'])
    except BaseException as error:
        state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED', failure=str(error))
        raise
    finally:
        state['finished_utc'] = utc()
        save(root / 'queue-status.json', state)
        tracked('EXITED')


if __name__ == '__main__':
    main()
