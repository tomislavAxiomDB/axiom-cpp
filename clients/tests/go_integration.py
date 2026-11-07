"""Run the Go SDK against the shared fixture, across an actual daemon crash."""
import argparse
import os
from pathlib import Path
import subprocess

from daemon_fixture import DaemonFixture

def main():
    parser = argparse.ArgumentParser()
    for name in ('daemon', 'initializer', 'root', 'test-binary'):
        parser.add_argument('--' + name, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    fixture = DaemonFixture(args.root, args.daemon, args.initializer)
    env = {**os.environ, 'AXIOMSDK_ADDRESS': fixture.address, 'AXIOMSDK_CA': str(fixture.ca),
        'AXIOMSDK_CERT': str(fixture.client_cert), 'AXIOMSDK_KEY': str(fixture.client_key),
        'AXIOMSDK_STATE': str(fixture.root)}
    try:
        fixture.start()
        for phase in ('seed', 'recover'):
            result = subprocess.run([args.test_binary, '-test.run', '^TestRealDaemon$', '-test.v'],
                env={**env, 'AXIOMSDK_PHASE': phase}, text=True, capture_output=True, timeout=30)
            (fixture.root / (phase + '.log')).write_text(result.stdout + result.stderr)
            print(result.stdout, result.stderr, flush=True)
            assert result.returncode == 0 and '--- PASS: TestRealDaemon' in result.stdout
            if phase == 'seed':
                fixture.stop(crash=True)
                fixture.start()
        fixture.stop()
        fixture.check_preserved()
        print('PASS Go SDK real RPC, binary data, transactions, namespace identities, retained retries and crash restart')
    finally:
        fixture.close()

if __name__ == '__main__': main()
