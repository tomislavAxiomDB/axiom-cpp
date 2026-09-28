#!/usr/bin/env python3
"""Read-only identity/inactivity check for an exactly frozen completed predecessor."""
import json
import pathlib
import subprocess
import sys


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def check(root):
    identity = json.loads((root / 'predecessor-identity.json').read_text())
    prior = pathlib.Path(identity['root'])
    assert prior.is_absolute() and prior.resolve() == prior and prior != root
    subprocess.run(['sha256sum', '-c', 'predecessor.sha256'], cwd=root, check=True)
    status = fields(prior / 'tracked-service.status')
    for key in ('unit', 'service_pid', 'service_start_ticks', 'ycsb_pid', 'ycsb_start_ticks', 'wrapper_pid'):
        assert status[key] == identity[key], (key, status.get(key), identity.get(key))
    assert status['state'] == 'EXITED' and status['exit'] == '0' and status['validation'] == 'PASS'
    assert status['permission_restore'] == 'PASS'
    for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        assert status[key].isdigit() and int(status[key]) > 1 and not pathlib.Path('/proc', status[key]).exists()
    for key, expected in (('MainPID', '0'), ('ActiveState', 'inactive')):
        actual = subprocess.check_output(['systemctl', '--user', 'show', status['unit'], '-p', key, '--value'], text=True).strip()
        assert actual == expected, (key, actual)
    subprocess.run(['sha256sum', '-c', 'completed-results.sha256'], cwd=prior, check=True)
    return identity


if __name__ == '__main__':
    print(json.dumps(check(pathlib.Path(sys.argv[1]).resolve()), indent=2))
