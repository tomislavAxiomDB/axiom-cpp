#!/usr/bin/env python3
"""Run the authorized 1B snapshot comparison serially in a tracked user service.

Inputs are immutable, successful qualification packets. No builds, retries,
database deletion, or follow-on benchmarks are performed by this coordinator.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'workloads'))
from snapshot_profile import check_service, environment, preflight, verify_packet_profile
from run_snapshot_cases import REPRESENTATIVE, command_for


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--axiom', required=True, type=Path)
    parser.add_argument('--rocksdb', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--unit', required=True)
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(exist_ok=True)
    if (root / 'comparison.json').exists():
        raise RuntimeError('comparison already attempted')
    if not args.unit.startswith('axiom-ycsb-eval-static-semantics-1b-') or not args.unit.endswith('.service'):
        raise RuntimeError('unexpected tracked unit name')
    pid = os.getpid()
    started = utc()
    state = {'state': 'RUNNING', 'started_utc': started, 'unit': args.unit,
             'service_pid': pid, 'arms': [], 'memory_max_bytes': None,
             'records': 1000000000, 'value_bytes': 128, 'churn_stride': 10,
             'writers': 16, 'memtable_mib': 608, 'queries': 200000, 'validation_keys': 200000,
             'allocation_policy': {'axiom': 'glibc', 'rocksdb': 'jemalloc'}}

    def tracked(status):
        (root / 'tracked-service.status').write_text(
            f'state={status}\nunit={args.unit}\nservice_scope=user\nstarted_utc={started}\n'
            f'service_pid={pid}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked service received signal {signum}')

    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    save(root / 'comparison.json', state)
    tracked('RUNNING')
    try:
        with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            check_service(args.unit)
            source = None
            for engine, packet in [('axiom', args.axiom.resolve()), ('rocksdb', args.rocksdb.resolve())]:
                manifest = json.loads((packet / 'manifest.json').read_text())
                if json.loads((packet / 'status.json').read_text())['state'] != 'PASS':
                    raise RuntimeError(f'{engine} qualification is incomplete')
                if manifest['engine'] != engine:
                    raise RuntimeError('engine packet mismatch')
                if hashlib.sha256((packet / (engine + '-snapshot-reads')).read_bytes()).hexdigest() != manifest['binary_sha256']:
                    raise RuntimeError('qualified binary changed')
                verify_packet_profile(packet, manifest)
                config = preflight(command_for(packet / (engine + '-snapshot-reads'), packet / 'representative',
                                               REPRESENTATIVE, True), engine, environment(engine))
                save(root / (engine + '-preflight.json'), config)
                workload = {key: value for key, value in manifest['sources'].items()
                            if key.startswith('bench/workloads/') and
                            (Path(key).suffix in ('.cpp', '.h', '.py', '.json') or Path(key).name == 'CMakeLists.txt')}
                if source is not None and source != workload:
                    raise RuntimeError('the engines do not share the exact workload sources')
                source = workload
                if (packet / 'measurement-status.json').exists():
                    raise RuntimeError('refusing to repeat an attempted arm')
            for engine, packet in [('axiom', args.axiom.resolve()), ('rocksdb', args.rocksdb.resolve())]:
                free = shutil.disk_usage(root).free
                if free < (400 << 30):
                    raise RuntimeError(f'{engine}: insufficient scratch headroom ({free} bytes free)')
                arm = {'engine': engine, 'packet': str(packet), 'started_utc': utc(),
                       'free_bytes_at_start': free, 'state': 'RUNNING'}
                state['arms'].append(arm)
                command = [sys.executable, str(packet / 'measure_snapshot.py'), str(packet)]
                with (root / (engine + '.log')).open('x') as log:
                    process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
                    arm.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat')
                               .read_text().rsplit(')', 1)[1].split()[19], command=command)
                    save(root / 'comparison.json', state)
                    arm['returncode'] = process.wait()
                arm.update(finished_utc=utc(), state='PASS' if arm['returncode'] == 0 else 'FAILED')
                save(root / 'comparison.json', state)
                if arm['returncode']:
                    raise RuntimeError(f'{engine} measurement failed; evidence retained')
            state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='FAILED', failure=str(error))
        raise
    finally:
        state['finished_utc'] = utc()
        save(root / 'comparison.json', state)
        tracked('EXITED')


if __name__ == '__main__':
    main()
