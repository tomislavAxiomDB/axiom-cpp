#!/usr/bin/env python3
"""Run the two qualified aggregate snapshot arms serially under a held flock."""
import datetime
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys


def main():
    root = Path(sys.argv[1]).resolve()
    unit = sys.argv[2]
    sys.path.insert(0, str(root / 'axiom'))
    from snapshot_profile import check_service, environment, preflight, verify_packet_profile
    from run_snapshot_cases import REPRESENTATIVE, QUALIFICATION, command_for
    import snapshot_raw_lifecycle as raw

    def utc():
        return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')

    def save(path, value):
        temporary = path.with_suffix(path.suffix + '.tmp')
        temporary.write_text(json.dumps(value, indent=2) + '\n')
        temporary.replace(path)

    started = utc()
    state = {'state': 'RUNNING', 'started_utc': started, 'unit': unit,
             'service_pid': os.getpid(), 'arms': [], 'records': 1000000000,
             'read_callers': 96, 'read_seconds': 60, 'writers': 16,
             'purpose': 'Aggregate snapshot throughput comparison'}

    def tracked(status):
        (root / 'tracked-service.status').write_text(
            f'state={status}\nunit={unit}\nservice_scope=user\nstarted_utc={started}\n'
            f'service_pid={os.getpid()}\nresult_dir={root}\n')

    def interrupted(signum, _frame):
        raise InterruptedError(f'tracked service received signal {signum}')

    signal.signal(signal.SIGTERM, interrupted)
    signal.signal(signal.SIGINT, interrupted)
    tracked('RUNNING')
    save(root / 'comparison.json', state)
    process = None
    try:
        check_service(unit)
        if json.loads((root / 'qualification-status.json').read_text())['state'] != 'PASS':
            raise RuntimeError('qualification incomplete')
        manifests = {}
        for engine in ('axiom', 'rocksdb'):
            packet = root / engine
            manifest = json.loads((packet / 'manifest.json').read_text())
            binary = packet / (engine + '-snapshot-reads')
            if hashlib.sha256(binary.read_bytes()).hexdigest() != manifest['binary_sha256']:
                raise RuntimeError('qualified binary changed')
            if (packet / 'measurement-status.json').exists():
                raise RuntimeError('measurement already attempted')
            for case in QUALIFICATION:
                result = json.loads((packet / case[0] / 'status.json').read_text())
                if result['state'] != 'PASS' or result['binary_sha256'] != manifest['binary_sha256']:
                    raise RuntimeError('qualification mismatch')
            verify_packet_profile(packet, manifest)
            config = preflight(command_for(binary, packet / 'representative', REPRESENTATIVE, True),
                               engine, environment(engine))
            save(root / (engine + '-preflight.json'), config)
            manifests[engine] = manifest
        if manifests['axiom']['sources'] != manifests['rocksdb']['sources']:
            raise RuntimeError('shared source mismatch')
        save(root / 'raw-preparation-check.json', raw.check())
        for engine in ('axiom', 'rocksdb'):
            packet = root / engine
            free = shutil.disk_usage(root).free
            if free < (400 << 30):
                raise RuntimeError(f'insufficient scratch headroom: {free}')
            arm = {'engine': engine, 'packet': str(packet), 'state': 'RUNNING',
                   'started_utc': utc(), 'free_bytes_at_start': free,
                   'binary_sha256': manifests[engine]['binary_sha256']}
            state['arms'].append(arm)
            command = [sys.executable, str(packet / 'measure_snapshot.py'), str(packet)]
            arm['command'] = command
            with (root / (engine + '-measurement.log')).open('x') as log:
                process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
                arm.update(pid=process.pid, start_ticks=Path(f'/proc/{process.pid}/stat')
                           .read_text().rsplit(')', 1)[1].split()[19])
                save(root / 'comparison.json', state)
                arm['returncode'] = process.wait()
            arm.update(finished_utc=utc(), state='PASS' if arm['returncode'] == 0 else 'FAILED')
            save(root / 'comparison.json', state)
            if arm['returncode']:
                raise RuntimeError(f'{engine} measurement failed; evidence retained')
        state['state'] = 'PASS'
    except BaseException as error:
        state.update(state='STOPPED' if isinstance(error, InterruptedError) else 'FAILED', failure=str(error))
        raise
    finally:
        # A guarded systemd stop signals the whole cgroup. Restore permissions
        # only after the measurement child and every native device user exit.
        if process is not None and process.poll() is None:
            process.wait(timeout=10)
        raw.restore(root / 'axiom')
        state['finished_utc'] = utc()
        save(root / 'comparison.json', state)
        tracked('EXITED')


if __name__ == '__main__':
    main()
