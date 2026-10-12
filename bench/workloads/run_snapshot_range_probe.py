#!/usr/bin/env python3
"""Verify the retained ge4htp16 post-v2 database; never prepare or reload it."""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess

from snapshot_profile import PROFILE_PATH, check_service, environment, preflight
from snapshot_raw_lifecycle import RAW, identity_idle, output, require

SOURCE = Path('/mnt/nvme1/axiom-snapshot-workload-qual.20261006.4g9s7_h6')
PREDECESSOR = Path('/mnt/nvme1/axiom-rocks-snapshot-restored-1b.20261006.ge4htp16')
PRIOR_UNIT = 'axiom-ycsb-eval-static-semantics-1b-ge4htp16.service'


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', required=True, type=Path)
    parser.add_argument('--unit', required=True)
    args = parser.parse_args()
    root = args.packet.resolve()
    require(args.unit.startswith('axiom-ycsb-eval-static-range-probe-') and args.unit.endswith('.service'), 'unit name')
    require(not (root / 'status.json').exists(), 'packet already attempted')
    started = utc()
    state = {'state': 'RUNNING', 'started_utc': started, 'unit': args.unit,
             'service_pid': os.getpid(), 'source_packet': str(SOURCE), 'database_reload': False}

    def tracked(status):
        (root / 'tracked-service.status').write_text(
            f'state={status}\nunit={args.unit}\nservice_scope=user\nstarted_utc={started}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked probe received signal {signum}')

    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    save(root / 'status.json', state)
    tracked('RUNNING')
    process = None
    changed_permissions = False
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            check_service(args.unit)
            binary = root / 'axiom-snapshot-range-probe'
            manifest = json.loads((root / 'manifest.json').read_text())
            require(hashlib.sha256(binary.read_bytes()).hexdigest() == manifest['binary_sha256'], 'binary digest')
            require((root / PROFILE_PATH.name).read_bytes() == PROFILE_PATH.read_bytes() ==
                    (SOURCE / PROFILE_PATH.name).read_bytes(), 'production profile')
            command = [str(binary), '--db', str(SOURCE / 'representative/db'),
                       '--profile-lock', str(root / PROFILE_PATH.name)]
            env = environment('axiom')
            save(root / 'preflight.json', preflight(command, 'axiom', env))
            prior = json.loads((PREDECESSOR / 'comparison.json').read_text())
            require(prior['unit'] == PRIOR_UNIT and prior['service_pid'] == 2867965 and
                    prior['state'] == 'FAILED', 'predecessor receipt')
            require(output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'MainPID', '--value') == '0' and
                    output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'ActiveState', '--value') == 'inactive',
                    'predecessor live')
            require(not Path('/proc/2868101').exists(), 'predecessor native live')
            rows = [json.loads(line) for line in (SOURCE / 'representative/output.jsonl').read_text().splitlines()]
            require(any(row.get('phase') == 'flush-v2' for row in rows) and
                    not any(row.get('phase') == 'write-v3' for row in rows), 'retained data phase')
            identity_idle()
            require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'original permissions')
            subprocess.run(['sudo', '-n', 'chown', 'ubuntu:ubuntu', RAW], check=True)
            changed_permissions = True
            subprocess.run(['sudo', '-n', 'chmod', '0600', RAW], check=True)
            state.update(permission_changed=True, command=command, binary_sha256=manifest['binary_sha256'])
            save(root / 'status.json', state)
            with (root / 'output.jsonl').open('x') as result, (root / 'engine.log').open('x') as log:
                process = subprocess.Popen(command, env=env, stdout=result, stderr=log)
                state.update(native_pid=process.pid, native_start_ticks=Path(f'/proc/{process.pid}/stat')
                             .read_text().rsplit(')', 1)[1].split()[19])
                save(root / 'status.json', state)
                state['returncode'] = process.wait()
            require(state['returncode'] == 0, 'native probe failed')
            results = [json.loads(line) for line in (root / 'output.jsonl').read_text().splitlines()]
            require(results[-1] == {'event': 'complete', 'status': 'PASS', 'point_checks': 12, 'seek_checks': 24},
                    'probe incomplete')
            state['state'] = 'PASS'
        except BaseException as error:
            state.update(state='FAILED', failure=str(error))
            raise
        finally:
            if process is not None and process.poll() is None:
                # systemd delivers the stop to the entire cgroup. Never issue
                # an unbound termination or restore permissions over a live DB.
                process.wait(timeout=10)
            if changed_permissions:
                identity_idle()
                subprocess.run(['sudo', '-n', 'chown', 'root:disk', RAW], check=True)
                subprocess.run(['sudo', '-n', 'chmod', '0660', RAW], check=True)
                require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'permission restoration')
                state['permission_restore'] = 'PASS'
            state['finished_utc'] = utc()
            save(root / 'status.json', state)
            tracked('EXITED')


if __name__ == '__main__':
    main()
