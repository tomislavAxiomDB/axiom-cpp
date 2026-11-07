#!/usr/bin/env python3
"""Run one sealed, tracked relational arm without changing the validated profile.

Run under the recorded user systemd unit. The process group accounts for client,
server, shared mappings and filesystem cache once. An explicitly supplied
raw_reset_formatter_manifest enables the established full-device reset before
a fresh Axiom lifecycle; completed database images are retained for review.
"""
import argparse
import datetime
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import signal
import stat
import subprocess
import sys
import time
from types import SimpleNamespace

from postgres_runtime import PostgresRuntime


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def read(path):
    return json.loads(Path(path).read_text())


def digest(path):
    value = hashlib.sha256()
    with Path(path).open('rb') as source:
        for block in iter(lambda: source.read(1024 * 1024), b''):
            value.update(block)
    return value.hexdigest()


def save(path, value):
    path = Path(path)
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def identity(pid):
    fields = Path('/proc', str(pid), 'stat').read_text().rsplit(')', 1)[1].split()
    return {'pid': pid, 'start_ticks': int(fields[19]), 'cpu_ticks': int(fields[11]) + int(fields[12])}


def catalog_nodes(nodes):
    # The reader returns allocation pairs as tuples; archived JSON uses lists.
    # Compare the same persistent representation, including every allocation bit.
    return {node['name'].decode(): {
        key: [list(pair) for pair in value] if key == 'allocations' else value
        for key, value in node.items() if key not in ('name', 'revision')
    } for node in nodes}


def catalog(plan):
    device = plan['raw_device']
    name = Path(device).name
    assert Path('/sys/class/block', name, 'device/serial').read_text().strip() == plan['raw_serial']
    deadline = time.monotonic() + 30
    while Path('/sys/class/block', name, 'inflight').read_text().split() != ['0', '0']:
        if time.monotonic() >= deadline:
            raise TimeoutError('Raw device not idle for catalog verification')
        time.sleep(0.01)
    spec = importlib.util.spec_from_file_location('relational_pool_reader', plan['catalog_reader'])
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    descriptor = os.open(device, os.O_RDONLY)
    try:
        info, nodes, used = module.load_catalog(lambda offset, size: os.pread(descriptor, size, offset),
                                                plan['raw_device_bytes'], plan['raw_capacity_bytes'])
    finally:
        os.close(descriptor)
    return {'info': info, 'nodes': catalog_nodes(nodes), 'allocated_bytes': len(used) * (1 << 20)}


def fresh_raw_pool(plan, packet, lock):
    """Use the established full-device reset under the held benchmark lock."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import raw_pool_lifecycle
    observer = SimpleNamespace(DEVICE=plan['raw_device'], SERIAL=plan['raw_serial'],
                               CAPACITY=plan['raw_capacity_bytes'], catalog=lambda: catalog(plan))
    return raw_pool_lifecycle.reset_pool(packet, 'pre-run', observer,
                                         Path(plan['raw_reset_formatter_manifest']), lock)


def cgroup_path():
    lines = Path('/proc/self/cgroup').read_text().splitlines()
    relative = next(line.split('::', 1)[1] for line in lines if line.startswith('0::'))
    return Path('/sys/fs/cgroup') / relative.lstrip('/')


def verify_memory_allowance(plan, group):
    """Refuse an ignored cap or an unrecorded change before creating a database."""
    policy = plan['memory_allowance']
    if policy == 'existing-unlimited':
        expected = {'memory.max': 'max', 'memory.high': 'max'}
    else:
        assert (policy, plan['engine']) in (('bounded-postgresql-v1', 'postgresql'),
                                           ('bounded-sqlite-v1', 'sqlite')), 'Unknown memory policy'
        limit = plan['memory_max_bytes']
        assert type(limit) is int and 0 < limit < 2**63, 'Invalid total memory allowance'
        assert plan['memory_swap_max_bytes'] == 0, 'Bounded run must not spill private memory to swap'
        expected = {'memory.max': str(limit), 'memory.high': 'max', 'memory.swap.max': '0'}
    for name, value in expected.items():
        actual = (group / name).read_text().strip()
        assert actual == value, f'Memory policy drift: {name}: {actual} != {value}'
    return expected


def sample(group, child, sequence):
    row = {'utc': utc(), 'monotonic_ns': time.monotonic_ns(), 'process': identity(child.pid)}
    for name in ('memory.current', 'memory.peak', 'memory.stat', 'memory.events', 'cpu.stat', 'io.stat'):
        path = group / name
        if path.exists():
            row[name] = path.read_text()
    for device in ('nvme1n1', 'nvme2n1'):
        row[device] = [int(n) for n in Path('/sys/class/block', device, 'stat').read_text().split()]
    row['client_status'] = Path('/proc', str(child.pid), 'status').read_text()
    if sequence % 60 == 0:
        row['processes'] = []
        for pid in (group / 'cgroup.procs').read_text().split():
            try:
                process = identity(int(pid))
                process['status'] = Path('/proc', pid, 'status').read_text()
                row['processes'].append(process)
            except (FileNotFoundError, ProcessLookupError):
                pass
    return row


def run_child(packet, command, environment, group, prefix, record):
    start = time.monotonic()
    with (packet / (prefix + '.jsonl')).open('w') as output, (packet / (prefix + '.stderr')).open('w') as errors, \
         (packet / (prefix + '-resources.jsonl')).open('w') as metrics:
        child = subprocess.Popen(command, cwd=packet, env=environment, stdout=output, stderr=errors)
        first = identity(child.pid)
        record.update(native_pid=child.pid, native_start_ticks=first['start_ticks'], command=command, phase=prefix)
        save(packet / 'run-status.json', record)
        with (packet / 'tracked-service.status').open('a') as status:
            status.write(f'native_pid={child.pid}\nnative_start_ticks={first["start_ticks"]}\nphase={prefix}\n')
        tick = time.monotonic()
        sequence = 0
        try:
            while True:
                done, status, usage = os.wait4(child.pid, os.WNOHANG)
                if done:
                    child.returncode = os.waitstatus_to_exitcode(status)
                    break
                try:
                    row = sample(group, child, sequence)
                    assert row['process']['start_ticks'] == first['start_ticks'], 'Native PID identity changed'
                    metrics.write(json.dumps(row, separators=(',', ':')) + '\n')
                    metrics.flush()
                except (FileNotFoundError, ProcessLookupError):
                    pass
                sequence += 1
                tick += 1
                time.sleep(max(0, tick - time.monotonic()))
        except BaseException:
            if child.poll() is None:
                assert identity(child.pid)['start_ticks'] == first['start_ticks']
                child.send_signal(signal.SIGTERM)
                child.wait(timeout=30)
            raise
    receipt = {'returncode': child.returncode, 'seconds': time.monotonic() - start, 'user_seconds': usage.ru_utime,
               'system_seconds': usage.ru_stime, 'peak_client_rss_kib': usage.ru_maxrss, 'collector': 'wait4'}
    save(packet / (prefix + '-result.json'), receipt)
    assert child.returncode == 0, f'{prefix} native process failed'
    events = [json.loads(line) for line in (packet / (prefix + '.jsonl')).read_text().splitlines()]
    assert events[-1]['event'] == 'complete' and events[-1]['status'] == 'PASS'
    assert not any(event['event'] == 'failure' for event in events)
    return events


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('plan', type=Path)
    args = parser.parse_args()
    plan = read(args.plan)
    packet, engine = Path(plan['packet']), plan['engine']
    assert engine in ('axiom', 'postgresql') and plan['profile'] == 'validated-production-v1'
    assert packet.is_dir() and not (packet / 'tracked-service.status').exists(), 'Arm already started'
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        for path, expected in read(plan['seal'])['files'].items():
            assert digest(path) == expected, f'Sealed input changed: {path}'
        for receipt in plan['qualification']:
            assert read(receipt)['returncode'] == 0, f'Qualification failed: {receipt}'
        group = cgroup_path()
        assert group.name == plan['unit'], 'Must run under the recorded tracked unit'
        effective_memory = verify_memory_allowance(plan, group)
        bounds = {}
        ancestor = group
        while ancestor != Path('/sys/fs/cgroup'):
            bounds[str(ancestor)] = {name: (ancestor / name).read_text().strip() for name in
                ('memory.max', 'memory.high', 'memory.swap.max', 'cpu.max') if (ancestor / name).exists()}
            ancestor = ancestor.parent
        save(packet / 'cgroup-allowance.json', bounds)
        save(packet / 'effective-memory-policy.json', {'policy': plan['memory_allowance'], 'effective': effective_memory})
        record = {'state': 'RUNNING', 'unit': plan['unit'], 'engine': engine, 'started_utc': utc(),
                  'controller_pid': os.getpid(), 'controller_start_ticks': identity(os.getpid())['start_ticks']}
        (packet / 'tracked-service.status').write_text(f'state=RUNNING\nunit={plan["unit"]}\nservice_pid={os.getpid()}\n'
            f'started_utc={record["started_utc"]}\nresult_dir={packet}\nservice_scope=user\n')
        save(packet / 'run-status.json', record)
        environment = {key: value for key, value in os.environ.items() if not key.startswith('AXIOM_') and
                       key not in ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_CONF', 'MALLOC_ARENA_MAX', 'ASAN_OPTIONS', 'UBSAN_OPTIONS')}
        environment.update(plan['environment'])
        environment['LD_LIBRARY_PATH'] = str(Path(plan['postgres_root']) / 'usr/lib/x86_64-linux-gnu')
        command = [plan['binary'], str(args.plan.resolve()), engine]
        checked = subprocess.run(command + ['--check-config'], env=environment, capture_output=True, text=True)
        (packet / 'preflight.jsonl').write_text(checked.stdout)
        (packet / 'preflight.stderr').write_text(checked.stderr)
        postgres = None
        changed_permissions = False
        original = None
        try:
            assert checked.returncode == 0, 'Configuration preflight failed before database creation'
            config = json.loads(checked.stdout.splitlines()[-1])
            assert config['axiom_effective'] == read(plan['engine_profile'])['engines']['axiom']
            foreign_keys = plan.get('foreign_keys', False)
            extra_indexes = plan.get('extra_indexes', False)
            assert type(foreign_keys) is bool and config['foreign_keys'] == foreign_keys
            assert type(extra_indexes) is bool and config['extra_indexes'] == extra_indexes
            assert not extra_indexes or (engine == 'axiom' and not foreign_keys)
            assert config['records'] == (1768361142 if foreign_keys or extra_indexes else 999561142)
            assert config['secondary_indexes'] == (4 if foreign_keys or extra_indexes else 1)
            assert config['base_rows'] == 941901142 and config['fk_constraints'] == (9 if foreign_keys else 0)
            assert config['mixed_profile'] == read(plan['mixed_profile'])
            if engine == 'postgresql':
                scratch = Path(plan['scratch'])
                assert not scratch.exists(), 'PostgreSQL scratch already exists'
                assert shutil.disk_usage(scratch.parent).free >= plan['minimum_scratch_free_bytes'], 'Insufficient scratch space'
                scratch.mkdir()
                postgres = PostgresRuntime(plan['postgres_root'], scratch,
                    read(plan['postgres_profile']) if 'postgres_profile' in plan else None)
                postgres.environment = environment
                assert postgres.connection == plan['postgres_connection'], 'PostgreSQL connection profile drift'
                postgres.start()
            else:
                device = plan['raw_device']
                empty = None
                if 'raw_reset_formatter_manifest' in plan:
                    empty = fresh_raw_pool(plan, packet, lock)
                original = os.stat(device)
                assert (original.st_uid, original.st_gid, stat.S_IMODE(original.st_mode)) == (0, 6, 0o660)
                assert not list(Path('/sys/class/block', Path(device).name, 'holders').iterdir())
                assert subprocess.run(['sudo', '-n', 'fuser', device], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 1
                subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), device], check=True)
                changed_permissions = True
                subprocess.run(['sudo', '-n', 'chmod', '600', device], check=True)
                before = catalog(plan)
                expected = empty if empty is not None else read(plan['retained_catalog'])
                assert before['nodes'] == expected['nodes'], 'Pool changed before database creation'
                namespace = Path(plan['axiom_path']).name
                assert not any(name == namespace or name.startswith(namespace + '/') for name in before['nodes'])
                free = plan['raw_capacity_bytes'] - before['info']['data_start_bytes'] - before['allocated_bytes']
                assert free >= plan['minimum_scratch_free_bytes'], 'Insufficient raw pool headroom'
                save(packet / 'catalog-before.json', before)
            events = run_child(packet, command, environment, group, 'run', record)
            measurement = next(event for event in events if event.get('phase') == 'mixed-measurement' and event['event'] == 'phase')
            assert measurement['seconds'] >= read(plan['mixed_profile'])['measurement_seconds'] and measurement['committed'] > 0
            assert measurement['attempts'] == measurement['committed'] + measurement['conflicts']
            assert all(measurement['by_type'][kind]['attempts'] > 0 for kind in
                       ('new-order', 'payment', 'order-status', 'delivery', 'stock-level'))
            complete = events[-1]
            save(packet / 'totals.json', complete)
            if postgres:
                started = time.monotonic()
                postgres.stop()
                shutdown = time.monotonic() - started
                started = time.monotonic()
                postgres.start()
                restart = time.monotonic() - started
                run_child(packet, command + ['--verify', str(packet / 'totals.json')], environment, group, 'server-restart', record)
                started = time.monotonic()
                postgres.stop()
                save(packet / 'server-lifecycle.json', {'shutdown_seconds': shutdown, 'restart_seconds': restart,
                    'final_shutdown_seconds': time.monotonic() - started, 'verification': 'PASS'})
                files = [path.stat() for path in postgres.data.rglob('*') if path.is_file()]
                save(packet / 'storage.json', {'scope': 'entire private PostgreSQL data directory after clean shutdown, including system files and WAL',
                    'files': len(files), 'logical_bytes': sum(s.st_size for s in files),
                    'allocated_bytes': sum(s.st_blocks * 512 for s in files)})
            else:
                after = catalog(plan)
                assert all(after['nodes'].get(name) == item for name, item in before['nodes'].items()), 'Retained pool data changed'
                save(packet / 'catalog-after.json', after)
            save(packet / 'summary.json', {'state': 'PASS', 'engine': engine, 'measurement': measurement,
                'complete': complete, 'baseline': plan['baseline'], 'memory_policy':
                    'existing unlimited service allowance' if plan['memory_allowance'] == 'existing-unlimited' else
                    f'whole-service memory.max={plan["memory_max_bytes"]} bytes, including page cache; swap disabled',
                'claim_limit': 'Measured footprints are not equal; no equal-memory or universal performance claim.',
                'storage_retained_for_review': True})
            record['state'] = 'PASS'
        except BaseException as error:
            record.update(state='FAILED', error=repr(error))
            raise
        finally:
            if postgres:
                try:
                    postgres.stop()
                    for path in Path(plan['scratch']).iterdir():
                        if path.is_file():
                            shutil.copy2(path, packet / path.name)
                except BaseException as error:
                    record.update(state='FAILED', postgres_cleanup_error=repr(error))
            if changed_permissions:
                rc = subprocess.run(['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', plan['raw_device']]).returncode
                rc |= subprocess.run(['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], plan['raw_device']]).returncode
                restored = os.stat(plan['raw_device'])
                matches = (restored.st_uid, restored.st_gid, stat.S_IMODE(restored.st_mode)) == \
                          (original.st_uid, original.st_gid, stat.S_IMODE(original.st_mode))
                record['permission_restore'] = 'PASS' if rc == 0 and matches else 'FAILED'
                if rc or not matches:
                    record['state'] = 'FAILED'
            save(packet / 'cgroup-final.json', {name: (group / name).read_text() for name in
                 ('memory.current', 'memory.peak', 'memory.stat', 'memory.events', 'cpu.stat', 'io.stat') if (group / name).exists()})
            record['finished_utc'] = utc()
            save(packet / 'run-status.json', record)
            with (packet / 'tracked-service.status').open('a') as status:
                status.write(f'state={"EXITED" if record["state"] == "PASS" else "FAILED"}\nfinished_utc={record["finished_utc"]}\n')
        assert record['state'] == 'PASS', record


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'Tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
