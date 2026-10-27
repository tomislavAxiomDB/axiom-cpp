#!/usr/bin/env python3
"""Explicitly run ONE reviewed full5B arm; no build or successor launch."""
import fcntl
import os
from pathlib import Path
import shutil
import signal
import stat
import subprocess
import sys

sys.dont_write_bytecode = True
from validate_plan import P, R, S, read, digest, validate_plan, validate_arm_predecessor, verify_references
from catalog_guard import make_idle_catalog
sys.path.insert(0, str(R))
import run_ycsb_pipeline_profile_v32 as lifecycle

DEVICE = lifecycle.DEVICE


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: run_arm.py a5b|b5b|c5b|d5b|e5b|f5b')
    name = sys.argv[1]
    assert name in read(S / 'plan.json')['order']
    packet = S / name
    plan = validate_plan(name)
    tracked = packet / 'tracked-service.status'
    assert not tracked.exists(), 'tracked arm already exists; preserve prior evidence'
    unit = 'axiom-ycsb-eval-static-' + name + '-pipeline-profile-v32-full5b.service'
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        validate_arm_predecessor(name)
        verify_references()
        lifecycle.idle_catalog = make_idle_catalog(lifecycle.observe.catalog)
        build = read(P.parent / 'benchmark-build.json')
        assert build['state'] == 'PASS' and digest(plan['argv'][0]) == build['binaries'][plan['argv'][0]]
        assert read(R / 'ycsb-namespace-checks-final/result.json')['state'] == 'PASS'
        assert Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() == lifecycle.observe.SERIAL
        assert subprocess.run(['sudo', '-n', 'fuser', DEVICE], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 1
        original = os.stat(DEVICE)
        assert (original.st_uid, original.st_gid, stat.S_IMODE(original.st_mode)) == (0, 6, 0o660)
        result = {'state': 'RUNNING', 'unit': unit, 'controller_pid': os.getpid(),
                  'started_utc': lifecycle.observe.utc()}
        lifecycle.save(packet / 'run-status.json', result)
        lifecycle.append(tracked, state='RUNNING', unit=unit, service_pid=os.getpid(),
                         started_utc=result['started_utc'], result_dir=packet, service_scope='user')
        changed = False
        try:
            environment = {key: value for key, value in os.environ.items() if not key.startswith('AXIOM_') and
                           key not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
            environment.update(plan['environment'])
            environment.update(TZ='UTC', LC_ALL='C', TMPDIR='/mnt/nvme1')
            subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), DEVICE], check=True)
            changed = True
            subprocess.run(['sudo', '-n', 'chmod', '600', DEVICE], check=True)
            # Existing constructor/configuration, memory, counters, native/reopen
            # checks and resource collection; no repeated qualification build.
            lifecycle.measured_and_reopen(plan, environment, packet)
            result['native_and_reopen'] = 'PASS'
            lifecycle.save(packet / 'run-status.json', result)
            lifecycle.archive_packet(packet, 'kv-' + name + '-pipeline-profile-v32-full5b-completed')
            if name != 'f5b':
                logical_root = next(arg.split('=', 1)[1] for arg in plan['argv'] if arg.startswith('axiom.dbpath='))
                lifecycle.delete_child(plan['namespace'], logical_root, packet, environment)
            # Keep completed F after its verified archive, matching the previous
            # full-campaign lifecycle. No new arm starts from that database.
            result['state'] = 'PASS'
            shutil.copy2(packet / 'summary.json', lifecycle.PRESERVE /
                         ('kv-' + name + '-pipeline-profile-v32-full5b-summary.json'))
        except BaseException as error:
            result.update(state='FAILED', error=repr(error))
            raise
        finally:
            if changed:
                rc = subprocess.run(['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', DEVICE]).returncode
                rc |= subprocess.run(['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], DEVICE]).returncode
                now = os.stat(DEVICE)
                restored = rc == 0 and (now.st_uid, now.st_gid, stat.S_IMODE(now.st_mode)) == (0, 6, 0o660)
                result['permission_restore'] = 'PASS' if restored else 'FAILED'
                if not restored:
                    result['state'] = 'FAILED'
            result['finished_utc'] = lifecycle.observe.utc()
            lifecycle.save(packet / 'run-status.json', result)
            lifecycle.save(lifecycle.PRESERVE / ('kv-' + name + '-pipeline-profile-v32-full5b-controller-final.json'), result)
            lifecycle.append(tracked, state='EXITED' if result['state'] == 'PASS' else 'FAILED',
                             exit=0 if result['state'] == 'PASS' else 1, finished_utc=result['finished_utc'])


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
