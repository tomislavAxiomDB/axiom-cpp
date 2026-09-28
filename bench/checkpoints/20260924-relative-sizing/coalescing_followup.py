#!/usr/bin/env python3
"""Complete explicitly qualified v5 ON candidate, then report. No control/stop/retry."""
import argparse
import json
import pathlib
import re
import subprocess
import sys

import followup
import prepare
from shared_followup import publish

HERE = pathlib.Path(__file__).resolve().parent
PREVIOUS = pathlib.Path('/home/ubuntu/axiom-relative-sizing-5b-on.20260924.7ly_i_ar')


def identity(path, config, sha):
    prepare.require(re.fullmatch('[0-9a-f]{64}', sha) is not None and
        config.get('root') == str(path) and config.get('candidate') == 'relative-sizing' and
        config.get('revision') == 'all-tier-growth-v5' and config.get('sharing') is True and
        config.get('qualification_only') is True and config.get('records') == 10_000_000 and
        config.get('operations') == 20_000_000 and config.get('binary_sha256') == sha and
        config.get('predecessor') == str(PREVIOUS), 'wrong v5 qualification identity')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('qualification', type=pathlib.Path)
    parser.add_argument('--sha256', required=True)
    args = parser.parse_args()
    root, qualified = args.root.resolve(), args.qualification.resolve()
    prepare.require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    config = json.loads((qualified/'candidate.json').read_text())
    identity(qualified, config, args.sha256)
    with (root/'qualification-identity.json').open('x') as out:
        json.dump(config, out, indent=2)
    try:
        publish(root, 'NATIVE_QUALIFICATION', qualification=str(qualified), unit=config['unit'])
        prepare.await_full(qualified)
        successor = json.loads((qualified/'next-run.json').read_text())
        full_root = pathlib.Path(successor['root'])
        full = json.loads((full_root/'candidate.json').read_text())
        prepare.require(full.get('sharing') is True and full.get('binary_sha256') == args.sha256 and
            full.get('revision') == 'all-tier-growth-v5' and full.get('predecessor') == str(qualified),
            'wrong full-scale successor')
        publish(root, 'FULL_RUNNING', successor=successor)
        followup.wait_inactive(successor['unit'], full_root/'tracked-service.status')
        publish(root, 'REPORTING_SUCCESSOR', successor=successor)
        subprocess.run([sys.executable, '-B', str(HERE/'finish.py'), str(full_root)], check=True)
        publish(root, 'COMPLETE', successor=successor)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


if __name__ == '__main__':
    main()
