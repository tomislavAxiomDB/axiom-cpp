#!/usr/bin/env python3
"""Tracked full-scale durable TX candidate; no pool formatting or image restore."""
import datetime
import fcntl
import hashlib
import importlib.util
import json
import os
import pathlib
import signal
import stat
import subprocess
import sys
import time

ROOT = pathlib.Path('/mnt/nvme1/axiom-pressure-service.20261020')
FOLLOWUPS = pathlib.Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT))
PACKET = FOLLOWUPS / 'tx'
UNIT = 'axiom-ycsb-eval-relational-durable-v32.service'
DEVICE = '/dev/nvme2n1'
CAPACITY = 2199023255552
SERIAL = 'AWS648C7147E0B6DA632'
STATUS = PACKET / 'tracked-service.status'

def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')

def write_json(path, value):
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(value, indent=2) + '\n')
    tmp.replace(path)

def append(**fields):
    with STATUS.open('a') as out:
        for key, value in fields.items():
            out.write(f'{key}={value}\n')

def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()

def catalog():
    assert pathlib.Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() == SERIAL
    deadline = time.monotonic() + 30
    while pathlib.Path('/sys/class/block/nvme2n1/inflight').read_text().split() != ['0', '0']:
        if time.monotonic() >= deadline: raise TimeoutError('device not idle for catalog check')
        time.sleep(0.01)
    path = '/mnt/nvme1/axiom-scan-empty-owner-release.20261011.233500/postrun/inspect_storage_pool.py'
    spec = importlib.util.spec_from_file_location('catalog_reader', path)
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    fd = os.open(DEVICE, os.O_RDONLY)
    try:
        info, nodes, used = mod.load_catalog(lambda at, n: os.pread(fd, n, at), 3750000000000, CAPACITY)
    finally:
        os.close(fd)
    identities = {n['name'].decode(): {k: v for k, v in n.items() if k not in ('name', 'revision')}
                  for n in nodes}
    return {'info': info, 'nodes': identities,
            'allocated_bytes': len(used) * (1 << 20)}

def process_sample(pid):
    p = pathlib.Path('/proc') / str(pid)
    fields = (p / 'stat').read_text().rsplit(')', 1)[1].split()
    result = {'utc': utc(), 'monotonic_ns': time.monotonic_ns(), 'pid': pid,
              'start_ticks': int(fields[19]), 'cpu_ticks': int(fields[11]) + int(fields[12]),
              'status': (p / 'status').read_text(), 'io': (p / 'io').read_text(),
              'device_stat': [int(x) for x in pathlib.Path('/sys/class/block/nvme2n1/stat').read_text().split()],
              'threads': []}
    for t in (p / 'task').iterdir():
        try:
            s = (t / 'stat').read_text(); tail = s.rsplit(')', 1)[1].split()
            result['threads'].append({'tid': int(t.name), 'name': s.split('(', 1)[1].rsplit(')', 1)[0],
                                      'state': tail[0], 'cpu_ticks': int(tail[11]) + int(tail[12]),
                                      'schedstat': (t / 'schedstat').read_text().strip(),
                                      'wchan': (t / 'wchan').read_text().strip()})
        except (FileNotFoundError, ProcessLookupError, PermissionError):
            pass
    for name in ('cpu', 'io', 'memory'):
        result[name + '_pressure'] = pathlib.Path('/proc/pressure', name).read_text()
    return result

def main():
    assert not STATUS.exists(), 'tracked run already exists'
    from followup_guards import validate_tx_plan, validate_tx_predecessors, verify_sources
    plan = validate_tx_plan()
    validate_tx_predecessors()
    verify_sources()
    lock = open('/mnt/nvme1/.axiom-benchmark.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    native_build = json.loads((FOLLOWUPS / 'native-build.json').read_text())
    assert native_build['state'] == 'PASS' and native_build['binary'] == plan['argv'][0]
    assert native_build['binary_sha256'] == plan['binary_sha256'] == digest(plan['argv'][0])
    append(state='RUNNING', unit=UNIT, service_pid=os.getpid(), started_utc=utc(),
           result_dir=PACKET, service_scope='user')
    original = os.stat(DEVICE)
    permission_changed = False
    result = {'started_utc': utc(), 'unit': UNIT, 'controller_pid': os.getpid()}
    try:
        assert (original.st_uid, original.st_gid, stat.S_IMODE(original.st_mode)) == (0, 6, 0o660)
        assert subprocess.run(['sudo','-n','fuser',DEVICE],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL).returncode == 1
        assert digest(plan['argv'][0]) == plan['binary_sha256']
        manifest = json.loads((ROOT / 'source-v32-manifest.json').read_text())
        for name, sha in manifest['files'].items():
            assert digest(pathlib.Path(manifest['snapshot']) / name) == sha, name
            if name.startswith(('src/','include/','bench/workloads/')):
                assert digest(pathlib.Path(manifest['source']) / name) == sha, name
        qual = json.loads((FOLLOWUPS / 'native-build.json').read_text())
        assert qual['state'] == 'PASS'
        assert qual['binary'] == plan['argv'][0] and qual['binary_sha256'] == plan['binary_sha256']
        assert qual['source_manifest'] == str(ROOT / 'source-v32-manifest.json')
        profile = json.loads((PACKET / 'snapshot_production_profile.json').read_text())
        mixed = json.loads((PACKET / 'relational_mixed_profile.json').read_text())
        assert mixed['transaction_callers'] == 96 and mixed['warmup_seconds'] == 600 and mixed['measurement_seconds'] == 1800
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
        env.update(plan['environment'])
        checked = subprocess.run(plan['argv'] + ['--check-config', '1'], env=env, cwd=PACKET,
                                 text=True, capture_output=True, timeout=60)
        (PACKET / 'launch-preflight.jsonl').write_text(checked.stdout)
        (PACKET / 'launch-preflight.stderr').write_text(checked.stderr)
        assert checked.returncode == 0, 'configuration preflight failed'
        config = next(json.loads(x) for x in checked.stdout.splitlines() if json.loads(x).get('event') == 'config')
        assert config['engine_config'] == profile['engines']['axiom']
        assert config['records'] == 999561142 and config['transaction_callers'] == 96
        assert config['mixed_profile'] == mixed
        append(configuration_preflight='PASS', binary_sha256=plan['binary_sha256'])
        subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), DEVICE], check=True)
        permission_changed = True
        subprocess.run(['sudo', '-n', 'chmod', '600', DEVICE], check=True)
        before = catalog(); write_json(PACKET / 'catalog-before.json', before)
        prior_growth = []
        for previous_name in ['relational-durable-v18', 'relational-durable-v19', 'relational-durable-v20', 'relational-durable-v21']:
            prior = json.loads((ROOT / previous_name / 'catalog-before.json').read_text())
            rows = [json.loads(line) for line in (ROOT / previous_name / 'diagnostic.jsonl').read_text().splitlines()]
            for row in rows:
                if row.get('event') == 'resources':
                    prior_growth.append(row['after']['shared_pool_peak_allocated_bytes'] - prior['allocated_bytes'])
            stopped = ROOT / previous_name / 'catalog-stopped.json'
            if stopped.exists():
                prior_growth.append(json.loads(stopped.read_text())['allocated_bytes'] - prior['allocated_bytes'])
        assert before['allocated_bytes'] + max(prior_growth) < CAPACITY - before['info']['data_start_bytes'], 'insufficient pool headroom'
        ns = pathlib.Path(plan['argv'][plan['argv'].index('--db') + 1]).name
        assert not any(n == ns or n.startswith(ns + '/') for n in before['nodes']), 'namespace exists'
        with (PACKET / 'diagnostic.jsonl').open('w') as out, (PACKET / 'stderr.log').open('w') as err, \
                (PACKET / 'resources.jsonl').open('w') as metrics:
            child = subprocess.Popen(plan['argv'], cwd=PACKET, env=env, stdout=out, stderr=err)
            first = process_sample(child.pid)
            result.update(native_pid=child.pid, native_start_ticks=first['start_ticks'], state='RUNNING')
            write_json(PACKET / 'run-status.json', result)
            append(native_pid=child.pid, native_start_ticks=first['start_ticks'])
            next_sample = time.monotonic()
            while child.poll() is None:
                try:
                    row = process_sample(child.pid)
                    assert row['start_ticks'] == first['start_ticks'], 'PID changed'
                    metrics.write(json.dumps(row, separators=(',', ':')) + '\n'); metrics.flush()
                except (FileNotFoundError, ProcessLookupError, PermissionError):
                    pass
                next_sample += 1
                time.sleep(max(0, next_sample - time.monotonic()))
            result['returncode'] = child.wait()
        result['native_finished_utc'] = utc()
        assert result['returncode'] == 0, 'native benchmark failed'
        validator = pathlib.Path(manifest['snapshot']) / 'bench/workloads/validate_relational_mixed.py'
        valid = subprocess.run([sys.executable, str(validator), str(PACKET / 'diagnostic.jsonl'),
                                '--durable-transactions'], text=True, capture_output=True)
        (PACKET / 'validation.log').write_text(valid.stdout + valid.stderr)
        assert valid.returncode == 0, 'native output/model validation failed'
        after = catalog(); write_json(PACKET / 'catalog-after.json', after)
        for name, identity in before['nodes'].items():
            assert after['nodes'].get(name) == identity, 'retained data changed: ' + name
        rows = [json.loads(line) for line in (PACKET / 'diagnostic.jsonl').read_text().splitlines()]
        measurement = next(r for r in rows if r.get('phase') == 'mixed-measurement' and r.get('event') == 'phase')
        complete = next(r for r in rows if r.get('event') == 'complete')
        summary = {'state': 'PASS', 'measurement': measurement, 'complete': complete,
                   'committed_s': measurement['committed_s'], 'peak_rss_kib': complete['peak_rss_kib'],
                   'baseline_committed_s': plan['baseline_committed_s'],
                   'throughput_change_percent': (measurement['committed_s'] / plan['baseline_committed_s'] - 1) * 100,
                   'baseline_peak_rss_kib': plan['baseline_peak_rss_kib'],
                   'comparison_caveat': plan['source_difference_caveat'],
                   'retained_database_unchanged': True,
                   'performance_acceptance': 'Requires review; correctness PASS is not performance acceptance.'}
        write_json(PACKET / 'summary.json', summary)
        result['state'] = 'PASS'
    except BaseException as error:
        result.update(state='FAILED', error=repr(error))
        raise
    finally:
        if permission_changed:
            restored = subprocess.run(['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', DEVICE]).returncode
            restored |= subprocess.run(['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], DEVICE]).returncode
            result['permission_restore'] = 'PASS' if restored == 0 else 'FAILED'
        result['finished_utc'] = utc()
        write_json(PACKET / 'run-status.json', result)
        append(state='EXITED' if result['state'] == 'PASS' else 'FAILED',
               exit=0 if result['state'] == 'PASS' else 1, finished_utc=utc())

if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
