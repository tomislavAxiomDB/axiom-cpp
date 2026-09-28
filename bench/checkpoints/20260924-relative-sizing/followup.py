#!/usr/bin/env python3
"""Finish the exact first candidate, qualify v3, then run/report its successor.

No benchmark stop, retry, control run, or concurrent build/storage workload.
The parent evaluation remains open after this continuation finishes.
"""
import argparse
import datetime
import json
import os
import pathlib
import subprocess
import sys
import time

import prepare
import qualify

FIRST = pathlib.Path('/home/ubuntu/axiom-relative-sizing-5b.20260924.rz9ucaie')
FIRST_SHA = 'e24d83471cc05b819b50413e36a602c3afbb4db167a75237bc4ad0b9ca68d504'
HERE = pathlib.Path(__file__).resolve().parent


def publish(root, state, **details):
    value = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                 state=state, first=str(FIRST), **details)
    temporary = root / 'status.new'
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    os.replace(temporary, root / 'status.json')
    print(json.dumps(value), flush=True)


def verify_first(config):
    prepare.require(config.get('root') == str(FIRST) and config.get('candidate') == 'relative-sizing'
        and config.get('binary_sha256') == FIRST_SHA and config.get('sharing') is False
        and config.get('records') == 5_000_000_000 and config.get('operations') == 1_000_000_000
        and config.get('qualification_only') is False, 'wrong first candidate')


def wait_inactive(unit, status_path, expected=None):
    while True:
        live = prepare.support.live(unit)
        if live['ActiveState'] not in ('active', 'activating', 'deactivating'):
            return
        if status_path.exists():
            actual = prepare.support.fields(status_path)
            prepare.require(actual.get('unit') == unit and
                live['MainPID'] in ('0', actual.get('service_pid')), 'active identity changed')
            if expected is not None:
                prepare.require(all(actual.get(k) == v for k, v in expected.items()),
                                'predecessor process identity changed')
        time.sleep(10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    root = parser.parse_args().root.resolve()
    prepare.require(root.is_dir() and not (root / 'status.json').exists(), 'no automatic restart')
    config = json.loads((FIRST / 'candidate.json').read_text())
    verify_first(config)
    old = prepare.support.fields(FIRST / 'tracked-service.status')
    expected = {k: old[k] for k in ('unit', 'service_pid', 'service_start_ticks',
        'ycsb_pid', 'ycsb_start_ticks', 'wrapper_pid', 'started_utc')}
    original = qualify.sources()
    with (root / 'expected-sources.json').open('x') as out:
        json.dump(original, out, indent=2)
    with (root / 'predecessor-identity.json').open('x') as out:
        json.dump(expected, out, indent=2)
    try:
        publish(root, 'WAITING_FOR_FIRST', unit=config['unit'], expected=expected)
        wait_inactive(config['unit'], FIRST / 'tracked-service.status', expected)
        prepare.require(qualify.sources() == original, 'next source changed while waiting')
        prepare.full_predecessor(FIRST, config)
        publish(root, 'REPORTING_FIRST')
        subprocess.run([sys.executable, '-B', str(HERE / 'finish.py'), str(FIRST)], check=True)
        publish(root, 'BUILDING_AND_TESTING_V3')
        subprocess.run([sys.executable, '-B', str(HERE / 'qualify.py'), '--revision', 'v3'], check=True)
        prepare.require(qualify.sources() == original, 'next source changed during qualification')
        qualified = prepare.launch(qualify_after=FIRST)
        publish(root, 'NATIVE_QUALIFICATION', qualification=qualified)
        prepare.await_full(pathlib.Path(qualified['root']))
        successor = json.loads((pathlib.Path(qualified['root']) / 'next-run.json').read_text())
        publish(root, 'FULL_RUNNING', qualification=qualified, successor=successor)
        new_root = pathlib.Path(successor['root'])
        wait_inactive(successor['unit'], new_root / 'tracked-service.status')
        publish(root, 'REPORTING_SUCCESSOR', successor=successor)
        subprocess.run([sys.executable, '-B', str(HERE / 'finish.py'), str(new_root)], check=True)
        publish(root, 'COMPLETE', successor=successor, parent_evaluation_complete=False)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


if __name__ == '__main__':
    main()
