#!/usr/bin/env python3
"""Hold only the known launcher while its independently scoped benchmark finishes."""
import argparse
import datetime
import json
import pathlib
import subprocess

ROOT = pathlib.Path('/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q')
UNIT = 'axiom-ycsb-eval-static-phases-pycz0c0q.service'
CHILD = 'axiom-ycsb-eval-static-phases-pycz0c0q-axiom-on.service'
RECEIPT = ROOT / 'routing-fix-launcher-hold.json'


def show(unit):
    text = subprocess.check_output(['systemctl', '--user', 'show', unit,
        '-p', 'MainPID', '-p', 'ActiveState', '-p', 'ControlGroup', '-p', 'FreezerState'], text=True)
    return dict(line.split('=', 1) for line in text.splitlines())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--release', action='store_true')
    args = parser.parse_args()
    launcher = show(UNIT)
    assert launcher['MainPID'] == '3560768' and launcher['ActiveState'] == 'active', launcher
    if args.release:
        receipt = json.loads(RECEIPT.read_text())
        assert receipt['launcher_pid'] == launcher['MainPID'] and receipt['state'] == 'HELD'
        assert launcher['FreezerState'] == 'frozen', launcher
        subprocess.run(['systemctl', '--user', 'thaw', UNIT], check=True)
        assert show(UNIT)['FreezerState'] == 'running'
        receipt.update(state='RELEASED', released_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
    else:
        assert not RECEIPT.exists(), 'hold already recorded'
        child = show(CHILD)
        assert child['MainPID'] == '3560793' and child['ActiveState'] == 'active', child
        assert child['FreezerState'] == 'running'
        assert child['ControlGroup'] != launcher['ControlGroup']
        assert not child['ControlGroup'].startswith(launcher['ControlGroup'] + '/')
        assert launcher['FreezerState'] == 'running'
        receipt = dict(state='REQUESTED', utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
            launcher_unit=UNIT, launcher_pid=launcher['MainPID'], child_unit=CHILD,
            child_pid=child['MainPID'], benchmark_stopped=False,
            reason='User authorized reachable-geometry implementation and regression tests; hold next launch only.')
        RECEIPT.write_text(json.dumps(receipt, indent=2) + '\n')
        subprocess.run(['systemctl', '--user', 'freeze', UNIT], check=True)
        try:
            assert show(UNIT)['FreezerState'] == 'frozen'
            assert show(CHILD)['FreezerState'] == 'running'
        except BaseException:
            subprocess.run(['systemctl', '--user', 'thaw', UNIT], check=True)
            raise
        receipt['state'] = 'HELD'
    RECEIPT.write_text(json.dumps(receipt, indent=2) + '\n')
    print(json.dumps(receipt, indent=2))


if __name__ == '__main__':
    main()
