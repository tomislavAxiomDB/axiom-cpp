#!/usr/bin/env python3
"""Run the authorized synchronous RocksDB comparison on its preserved profile."""
import datetime
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parent
PACKET = ROOT / 'rocks-durable-tx'
UNIT = 'axiom-ycsb-eval-rocks-durable-tx.service'
STATUS = PACKET / 'tracked-service.status'

def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')

def save(name, value):
    path = PACKET / name
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(value, indent=2) + '\n')
    tmp.replace(path)

def append(**fields):
    with STATUS.open('a') as out:
        for key, value in fields.items():
            out.write(f'{key}={value}\n')

def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def sample(pid):
    p = Path('/proc') / str(pid)
    tail = (p / 'stat').read_text().rsplit(')', 1)[1].split()
    row = {'utc': utc(), 'monotonic_ns': time.monotonic_ns(), 'pid': pid,
           'start_ticks': int(tail[19]), 'cpu_ticks': int(tail[11]) + int(tail[12]),
           'status': (p / 'status').read_text(), 'io': (p / 'io').read_text(),
           'device_stat': [int(x) for x in Path('/sys/class/block/nvme1n1/stat').read_text().split()]}
    row['pressure'] = {name: Path('/proc/pressure', name).read_text()
                       for name in ('cpu', 'io', 'memory')}
    row['filesystem_free_bytes'] = shutil.disk_usage(PACKET).free
    return row

def calibration(label, plan, env):
    cal_env = env | plan['filesystem_calibration'] | {'DEV_FILE': str(PACKET / 'device-calibration.bin')}
    with (PACKET / f'calibration-{label}.log').open('w') as log:
        result = subprocess.run(['bash', str(PACKET / 'fiocal.sh'), f'durable-tx-{label}'],
                                cwd=PACKET, env=cal_env, stdout=log, stderr=subprocess.STDOUT)
    contents = (PACKET / f'calibration-{label}.log').read_text()
    assert result.returncode == 0 and 'FIOCAL ' in contents and 'SUSPECT' not in contents, \
        'invalid filesystem calibration: ' + label

def main():
    assert not STATUS.exists(), 'comparison already started'
    plan = json.loads((PACKET / 'plan.json').read_text())
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        state = {'state': 'PREFLIGHT', 'controller_pid': os.getpid(), 'unit': UNIT, 'started_utc': utc()}
        append(state='RUNNING', unit=UNIT, service_pid=os.getpid(), service_scope='user',
               started_utc=state['started_utc'], result_dir=PACKET)
        try:
            for name, sha in plan['files'].items():
                assert digest(PACKET / name) == sha, 'frozen comparison file changed: ' + name
            assert Path('/sys/class/block/nvme1n1/device/serial').read_text().strip() == plan['filesystem_device_serial']
            assert subprocess.check_output(['findmnt', '-n', '-o', 'SOURCE', '--target', str(PACKET)], text=True).strip() == '/dev/nvme1n1'
            free = shutil.disk_usage(PACKET).free
            save('headroom-before.json', {'free_bytes': free, 'required_bytes': plan['headroom_bytes']})
            assert free >= plan['headroom_bytes'], 'insufficient filesystem headroom'
            args = dict(zip(plan['argv'][1::2], plan['argv'][2::2]))
            assert args['--durability'] == 'sync' and args['--profile'] == 'validated-production-v1'
            db = Path(args['--db'])
            assert db == PACKET / 'rocksdb/db' and not db.exists() and not db.parent.is_symlink()
            db.parent.mkdir(exist_ok=True)
            env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
                   k not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
            env.update(plan['environment'])
            checked = subprocess.run(plan['argv'] + ['--check-config', '1'], cwd=PACKET, env=env,
                                     text=True, capture_output=True, timeout=60)
            (PACKET / 'launch-preflight.jsonl').write_text(checked.stdout)
            (PACKET / 'launch-preflight.stderr').write_text(checked.stderr)
            assert checked.returncode == 0, 'configuration preflight failed'
            config = next(json.loads(x) for x in checked.stdout.splitlines() if json.loads(x).get('event') == 'config')
            assert config['engine_config'] == plan['effective_configuration_must_equal']
            assert config['records'] == 999561142 and config['transaction_callers'] == 96
            assert config['wal'] == 'on' and config['transaction_sync'] is True
            assert config['mixed_profile'] == json.loads((PACKET / 'relational_mixed_profile.json').read_text())
            append(configuration_preflight='PASS', binary_sha256=plan['files']['rocksdb-relational-mixed'])
            state['state'] = 'CALIBRATION_BEFORE'; save('run-status.json', state)
            calibration('before', plan, env)
            with (PACKET / 'diagnostic.jsonl').open('w') as out, (PACKET / 'stderr.log').open('w') as err, \
                    (PACKET / 'resources.jsonl').open('w') as metrics:
                child = subprocess.Popen(plan['argv'], cwd=PACKET, env=env, stdout=out, stderr=err)
                first = sample(child.pid)
                state.update(state='RUNNING', native_pid=child.pid, native_start_ticks=first['start_ticks'])
                save('run-status.json', state)
                append(native_pid=child.pid, native_start_ticks=first['start_ticks'])
                next_sample = time.monotonic()
                while child.poll() is None:
                    try:
                        row = sample(child.pid)
                        assert row['start_ticks'] == first['start_ticks'], 'native process identity changed'
                        metrics.write(json.dumps(row, separators=(',', ':')) + '\n'); metrics.flush()
                    except (FileNotFoundError, ProcessLookupError):
                        pass
                    next_sample += 1
                    time.sleep(max(0, next_sample - time.monotonic()))
                state['returncode'] = child.wait()
            state['native_finished_utc'] = utc()
            assert state['returncode'] == 0, 'native comparison failed'
            valid = subprocess.run([sys.executable, str(PACKET / 'validate_relational_mixed.py'),
                                    str(PACKET / 'diagnostic.jsonl'), '--durable-transactions'],
                                   cwd=PACKET, text=True, capture_output=True)
            (PACKET / 'validation.log').write_text(valid.stdout + valid.stderr)
            assert valid.returncode == 0, 'model/reopen validation failed'
            state['state'] = 'CALIBRATION_AFTER'; save('run-status.json', state)
            calibration('after', plan, env)
            rows = [json.loads(x) for x in (PACKET / 'diagnostic.jsonl').read_text().splitlines()]
            measurement = next(r for r in rows if r.get('event') == 'phase' and r.get('phase') == 'mixed-measurement')
            complete = next(r for r in rows if r.get('event') == 'complete')
            save('summary.json', {'state': 'PASS', 'measurement': measurement, 'complete': complete,
                                 'committed_s': measurement['committed_s'], 'peak_rss_kib': complete['peak_rss_kib'],
                                 'transaction_sync': True, 'wal': 'on', 'comparison_contract': plan['comparison_contract']})
            state['state'] = 'PASS'
        except BaseException as error:
            state.update(state='FAILED', error=repr(error))
            raise
        finally:
            state['finished_utc'] = utc(); save('run-status.json', state)
            append(state='EXITED' if state['state'] == 'PASS' else 'FAILED',
                   exit=0 if state['state'] == 'PASS' else 1, finished_utc=state['finished_utc'])

if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked comparison received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
