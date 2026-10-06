#!/usr/bin/env python3
"""Measure a qualified candidate against the retained post-v3 1B database."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import time

from run_batch_cases import save, utc
from run_snapshot_cases import QUALIFICATION, REPRESENTATIVE, command_for
from snapshot_profile import PROFILE_PATH, check_service, environment, preflight, verify_packet_profile
from snapshot_raw_lifecycle import RAW, identity_idle, output, require
from validate_snapshot_reads import validate_reopen

BASELINE = Path('/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y')
PRIOR_UNIT = 'axiom-ycsb-eval-static-snapshot-throughput-ide-rx2y.service'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', required=True, type=Path)
    parser.add_argument('--unit', required=True)
    args = parser.parse_args()
    root = args.packet.resolve()
    started = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    state = {'state': 'RUNNING', 'started_utc': started, 'unit': args.unit,
             'service_pid': os.getpid(), 'baseline': str(BASELINE),
             'database_reload': False, 'data_version': 3}

    def tracked(status):
        (root / 'tracked-service.status').write_text(
            f'state={status}\nunit={args.unit}\nservice_scope=user\nstarted_utc={started}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked reopen received signal {signum}')

    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    process = None
    changed_permissions = False
    require(not (root / 'reopen-status.json').exists(), 'reopen already attempted')
    save(root / 'reopen-status.json', state)
    tracked('RUNNING')
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            check_service(args.unit)
            manifest = json.loads((root / 'manifest.json').read_text())
            binary = root / 'axiom-snapshot-reads'
            digest = hashlib.sha256(binary.read_bytes()).hexdigest()
            require(digest == manifest['binary_sha256'], 'qualified binary changed')
            verify_packet_profile(root, manifest)
            for case in QUALIFICATION:
                result = json.loads((root / case[0] / 'status.json').read_text())
                reopened = json.loads((root / case[0] / 'reopen-validation.json').read_text())
                require(result['state'] == 'PASS' and result['binary_sha256'] == digest and
                        result.get('reopen_returncode') == 0 and reopened['status'] == 'PASS',
                        'candidate reopen qualification incomplete')
            prior = json.loads((BASELINE / 'comparison.json').read_text())
            require(prior['state'] == 'PASS' and prior['unit'] == PRIOR_UNIT and
                    prior['service_pid'] == 3002904, 'comparison incomplete or predecessor mismatch')
            require(output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'MainPID', '--value') == '0' and
                    output('systemctl', '--user', 'show', PRIOR_UNIT, '-p', 'ActiveState', '--value') == 'inactive',
                    'comparison service still active')
            require(not Path('/proc/3003039').exists(), 'baseline native still live')
            baseline = BASELINE / 'axiom/representative'
            receipt = json.loads((baseline / 'validation.json').read_text())
            require(receipt['status'] == 'PASS' and receipt['model_checks'] == 5, 'baseline validation incomplete')
            original = json.loads((baseline / 'status.json').read_text())
            require(original['state'] == 'PASS' and original['native_pid'] == 3003039 and
                    original['native_start_ticks'] == '170260388', 'baseline native identity mismatch')
            expected = json.loads((baseline / 'expected.json').read_text())
            command = [*command_for(binary, baseline, REPRESENTATIVE, True), '--reopen-only', '1']
            env = environment('axiom')
            save(root / 'reopen-preflight.json', preflight(command, 'axiom', env))
            state.update(command=command, binary_sha256=digest,
                         baseline_output_sha256=hashlib.sha256((baseline / 'output.jsonl').read_bytes()).hexdigest())
            identity_idle()
            require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'original permissions')
            subprocess.run(['sudo', '-n', 'chown', 'ubuntu:ubuntu', RAW], check=True)
            changed_permissions = True
            subprocess.run(['sudo', '-n', 'chmod', '0600', RAW], check=True)
            state['permission_changed'] = True
            save(root / 'reopen-status.json', state)
            with (root / 'reopen-output.jsonl').open('x') as result, \
                    (root / 'reopen-engine.log').open('x') as log:
                process = subprocess.Popen(command, env=env, stdout=result, stderr=log)
                state.update(native_pid=process.pid, native_start_ticks=Path(f'/proc/{process.pid}/stat')
                             .read_text().rsplit(')', 1)[1].split()[19])
                save(root / 'reopen-status.json', state)
                state['returncode'] = process.wait()
            require(state['returncode'] == 0, 'native reopen failed')
            result = validate_reopen(root / 'reopen-output.jsonl', expected)
            rows = [json.loads(line) for line in (root / 'reopen-output.jsonl').read_text().splitlines()]
            original_rows = [json.loads(line) for line in (baseline / 'output.jsonl').read_text().splitlines()]
            resources = next(row for row in rows if row['event'] == 'resources')
            original_resources = next(row for row in original_rows
                                      if row['event'] == 'resources' and row['phase'] == 'reopened')
            require(resources['physical_route_entries'] == original_resources['physical_route_entries'],
                    'physical route population changed; inspect before accepting the candidate')
            require(resources['routing_bytes_without_fences'] == original_resources['routing_bytes_without_fences'],
                    'reopen retained a different routing allocation after final trimming')
            baseline_seconds = next(row['seconds'] for row in original_rows
                                    if row['event'] == 'maintenance' and row['phase'] == 'reopen')
            result.update(baseline_reopen_seconds=baseline_seconds,
                          speedup=baseline_seconds / result['reopen_seconds'],
                          baseline_full_run_max_rss_kib=receipt['max_rss_kib'],
                          resources=resources, baseline_resources=original_resources)
            save(root / 'reopen-validation.json', result)
            state.update(state='PASS', reopen_seconds=result['reopen_seconds'],
                         baseline_reopen_seconds=baseline_seconds, speedup=result['speedup'])
        except BaseException as error:
            state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED', failure=str(error))
            raise
        finally:
            if process is not None and process.poll() is None:
                # A guarded stop signals this entire cgroup. Never restore
                # permissions or terminate an unbound PID while a DB is live.
                process.wait()
            if changed_permissions:
                identity_idle()
                subprocess.run(['sudo', '-n', 'chown', 'root:disk', RAW], check=True)
                subprocess.run(['sudo', '-n', 'chmod', '0660', RAW], check=True)
                require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'permission restoration')
                state['permission_restore'] = 'PASS'
            state['finished_utc'] = utc()
            save(root / 'reopen-status.json', state)
            tracked('EXITED')


if __name__ == '__main__':
    main()
