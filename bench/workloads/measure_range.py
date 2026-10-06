#!/usr/bin/env python3
"""Bracket one qualified range candidate with device calibration; no retries.

The caller must hold /mnt/nvme1/.axiom-benchmark.lock for this complete script.
The packet retains binaries, source/manifest, scripts and every calibration file.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

from run_batch_cases import utc
from run_range_cases import QUALIFICATION


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('packet', type=Path)
    args = parser.parse_args()
    root = args.packet.resolve()
    manifest = json.loads((root / 'manifest.json').read_text())
    digest = hashlib.sha256((root / 'axiom-range-delete').read_bytes()).hexdigest()
    if digest != manifest['binary_sha256']:
        raise RuntimeError('binary differs from manifest')
    for case in QUALIFICATION:
        result = json.loads((root / case[0] / 'status.json').read_text())
        if result['state'] != 'PASS' or result['binary_sha256'] != digest:
            raise RuntimeError('all fixed cases must qualify this binary before calibration')
    path = root / 'measurement-status.json'
    if path.exists():
        raise RuntimeError('measurement already attempted; evidence cannot be overwritten')
    state = {'state': 'RUNNING', 'started_utc': utc(), 'steps': [], 'binary_sha256': digest}

    def save():
        path.write_text(json.dumps(state, indent=2) + '\n')

    def run(name, command, environment):
        step = {'name': name, 'command': command, 'started_utc': utc()}
        state['steps'].append(step)
        with (root / (name + '.log')).open('x') as log:
            process = subprocess.Popen(command, env=environment, stdout=log, stderr=subprocess.STDOUT)
            step.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat')
                        .read_text().rsplit(')', 1)[1].split()[19])
            state['active_step'] = name
            save()
            step['returncode'] = process.wait()
        step['finished_utc'] = utc()
        save()
        return step['returncode']

    env = os.environ.copy()
    calibration = {**env, 'DEV_FILE': str(root / 'device-calibration.bin'),
                   'SIZE': '4G', 'DUR': '30', 'DURC': '30'}
    save()
    try:
        before = run('calibration-before', ['bash', str(root / 'fiocal.sh'), 'range-before'], calibration)
        if before or 'SUSPECT' in (root / 'calibration-before.log').read_text():
            raise RuntimeError('pre-calibration failed or was internally inconsistent')
        native = run('representative-driver', [sys.executable, str(root / 'run_range_cases.py'),
                     str(root), 'representative'], env)
        after = run('calibration-after', ['bash', str(root / 'fiocal.sh'), 'range-after'], calibration)
        if native:
            raise RuntimeError('representative native/model validation failed')
        if after or 'SUSPECT' in (root / 'calibration-after.log').read_text():
            raise RuntimeError('post-calibration failed or was internally inconsistent')
        state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='FAILED', failure=str(error))
        raise
    finally:
        state['finished_utc'] = utc()
        state.pop('active_step', None)
        save()


if __name__ == '__main__':
    main()
