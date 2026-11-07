"""Exercise the installed axiomsh entry point across processes and restart."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tests'))
from daemon_fixture import DaemonFixture

def main():
    parser = argparse.ArgumentParser()
    for name in ('daemon', 'initializer', 'shell', 'root'): parser.add_argument('--' + name, required=True)
    args = parser.parse_args(); os.umask(0o077)
    fixture = DaemonFixture(args.root, args.daemon, args.initializer)
    state = fixture.root / 'receipt.json'
    argv = [args.shell, '--target', fixture.address, '--ca', str(fixture.ca), '--cert', str(fixture.client_cert),
        '--key', str(fixture.client_key), '--timeout-seconds', '1', '--max-request-bytes', '16384',
        '--max-response-bytes', '65536', '--max-command-bytes', '65536',
        '--session-state', str(state), '--session-lifetime-ms', '60000']
    count = 0
    def shell(commands, expected=0):
        nonlocal count
        count += 1
        result = subprocess.run(argv, input=''.join(json.dumps(c) + '\n' for c in commands), text=True,
                                capture_output=True, timeout=15)
        (fixture.root / f'shell-{count}.log').write_text(result.stdout + result.stderr)
        assert result.returncode == expected, result.stdout + result.stderr
        return [json.loads(line) for line in result.stdout.splitlines()]
    try:
        fixture.start()
        rows = shell([{'op': 'put', 'key': {'base64': 'c2hlbGwA/w=='}, 'value': 'v', 'durability': 'sync'},
                      {'op': 'get', 'key': {'base64': 'c2hlbGwA/w=='}}])
        assert rows[1]['result']['value'] == 'dg=='
        original = json.loads(state.read_text())
        assert original['session']['next_request_number'] == 2
        shell([{'op': 'begin', 'mode': 'optimistic', 'durability': 'sync'},
               {'op': 'tx-write', 'kind': 'put', 'key': 'shell-tx', 'value': 'committed'},
               {'op': 'commit'}])
        assert json.loads(state.read_text())['session']['session_id'] == original['session']['session_id']
        fixture.stop(crash=True); fixture.start()
        rows = shell([{'op': 'scan', 'begin': 'shell', 'end': 'shelm', 'limit': 16}])
        assert len([r for r in rows if r.get('event') == 'record']) == 2 and rows[-1]['result']['complete']
        rows = shell([{'op': 'put', 'key': 'rejected', 'value': 'v'},
                      {'op': 'put', 'key': 'must-not-execute', 'value': 'v', 'durability': 'sync'}], expected=1)
        assert len(rows) == 1 and not rows[0]['ok']
        rows = shell([{'op': 'get', 'key': 'must-not-execute'}], expected=1)
        assert rows[0]['error']['code'] == 1
        shell([{'op': 'create-namespace', 'name': 'shell-ns'}])
        rows = shell([{'op': 'namespaces', 'limit': 16}])
        identity = next(n['id'] for n in rows[0]['result']['namespaces'] if n['name'] == 'shell-ns')
        shell([{'op': 'drop-namespace', 'name': 'shell-ns', 'expected_id': identity}, {'op': 'session-close'}])
        shell([{'op': 'put', 'key': 'closed', 'value': 'v', 'durability': 'sync'}], expected=1)
        fixture.stop(); fixture.check_preserved()
        print('PASS installed axiomsh binary data, durable receipt reuse, transactions, namespace administration, script failure and daemon restart')
    finally:
        fixture.close()

if __name__ == '__main__': main()
