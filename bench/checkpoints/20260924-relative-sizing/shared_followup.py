#!/usr/bin/env python3
"""Finish an explicitly launched v3 sharing-on qualification, full run and report.

No control, stop, retry or engine build. This continuation is launched only
after the sharing-off result has been reviewed and the qualification started.
"""
import argparse
import datetime
import json
import os
import pathlib
import subprocess
import sys

import followup
import prepare

HERE = pathlib.Path(__file__).resolve().parent
OFF = pathlib.Path('/home/ubuntu/axiom-relative-sizing-5b.20260924.q1x5xi4s')
SHA = '747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f'


def qualification_identity(path, config):
    prepare.require(config.get('root') == str(path) and
        config.get('candidate') == 'relative-sizing' and
        config.get('revision') == 'full-feeder-v3' and
        config.get('records') == 10_000_000 and config.get('operations') == 20_000_000 and
        config.get('qualification_only') is True and config.get('sharing') is True and
        config.get('predecessor') == str(OFF) and config.get('binary_sha256') == SHA,
        'wrong sharing-on qualification')


def publish(root, state, **details):
    value = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                 state=state, parent_evaluation_complete=False, **details)
    temporary = root/'status.new'
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    os.replace(temporary, root/'status.json')
    print(json.dumps(value), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('qualification', type=pathlib.Path)
    args = parser.parse_args()
    root, qualification = args.root.resolve(), args.qualification.resolve()
    prepare.require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    config = json.loads((qualification/'candidate.json').read_text())
    qualification_identity(qualification, config)
    with (root/'qualification-identity.json').open('x') as out:
        json.dump(config, out, indent=2)
    try:
        publish(root, 'NATIVE_QUALIFICATION', qualification=str(qualification), unit=config['unit'])
        # Native completion, exact source/binary/settings and inactive-process
        # checks inside await_full/launch gate the next raw-device use.
        prepare.await_full(qualification)
        successor = json.loads((qualification/'next-run.json').read_text())
        new_root = pathlib.Path(successor['root'])
        full = json.loads((new_root/'candidate.json').read_text())
        prepare.require(full.get('sharing') is True and full.get('binary_sha256') == SHA and
            full.get('predecessor') == str(qualification), 'full successor identity changed')
        publish(root, 'FULL_RUNNING', successor=successor)
        followup.wait_inactive(successor['unit'], new_root/'tracked-service.status')
        publish(root, 'REPORTING_SUCCESSOR', successor=successor)
        subprocess.run([sys.executable, '-B', str(HERE/'finish.py'), str(new_root)], check=True)
        publish(root, 'COMPLETE', successor=successor)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


if __name__ == '__main__':
    main()
