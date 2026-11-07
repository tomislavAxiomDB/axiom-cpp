#!/usr/bin/env python3
"""Clear the dedicated raw NVMe before and after each benchmark lifecycle.

The user requires the *whole physical device* to be discarded between runs.
The existing Axiom pool geometry remains the first 2 TiB. Receipts, catalogs,
logs, sources and binaries must be on other devices. Call reset_pool only under
the benchmark lock; load, workload and reopen are one lifecycle.
"""
import fcntl
import json
import os
from pathlib import Path
import stat
import subprocess
import time

import build_ycsb_verified as builder

DEVICE = '/dev/nvme2n1'
SERIAL = 'AWS648C7147E0B6DA632'
PHYSICAL_BYTES = 3_750_000_000_000
CAPACITY_BYTES = 2_199_023_255_552
LOCK_PATH = Path('/mnt/nvme1/.axiom-benchmark.lock')


class DeviceOpenUsersError(RuntimeError):
    """A successful fuser check found an open device user."""


def verify_formatter(path):
    """Verify the formatter's own sealed engine, independently of the test build."""
    path = Path(path).resolve()
    manifest = json.loads(path.read_text())
    if manifest.get('schema') != 1 or manifest.get('state') != 'PASS':
        raise RuntimeError('formatter manifest is not qualified')
    recorded_parent = manifest['parent_build_manifest']
    expected_parent = Path(recorded_parent['path']).resolve()
    if expected_parent.name != 'build-manifest.json' or recorded_parent['sha256'] != builder.digest(expected_parent):
        raise RuntimeError('formatter parent engine manifest changed')
    parent = builder.verify(expected_parent.parent)
    for item in [manifest['binary'], manifest['source'], *manifest['inputs']]:
        if builder.digest(item['path']) != item['sha256']:
            raise RuntimeError('formatter input or binary changed: ' + item['path'])
    source = Path(parent['source_directory']) / 'tools/storage_admin.cpp'
    if Path(manifest['source']['path']).resolve() != source.resolve():
        raise RuntimeError('formatter source is outside the qualified source tree')
    sealed = {Path(v['path']).resolve(): v['sha256'] for v in parent['artifacts'].values()}
    inputs = {Path(v['path']).resolve(): v['sha256'] for v in manifest['inputs']}
    build_dir = Path(parent['build_directory'])
    for relative in ('axiom-build/libaxiom_core.a', 'axiom-build/lib/rinne/librinne_rt.a'):
        archive = (build_dir / relative).resolve()
        if archive not in sealed or inputs.get(archive) != sealed[archive]:
            raise RuntimeError('formatter does not use both qualified engine archives')
    return manifest


def _output(*argv):
    return subprocess.check_output(argv, text=True).strip()


def outside_device(paths, device_number):
    for path in paths:
        path = Path(path).resolve()
        while not path.exists():
            parent = path.parent
            if parent == path:
                raise RuntimeError('artifact parent does not exist')
            path = parent
        if os.stat(path).st_dev == device_number:
            raise RuntimeError('artifact or log path is on the raw benchmark device: ' + str(path))


def check_device(packet, observe, artifact_paths=()):
    if (observe.DEVICE, observe.SERIAL, observe.CAPACITY) != (DEVICE, SERIAL, CAPACITY_BYTES):
        raise RuntimeError('raw observer identity or pool geometry differs')
    raw = Path(DEVICE)
    identity = raw.stat()
    if not stat.S_ISBLK(identity.st_mode) or raw.is_symlink() or raw.resolve() != raw:
        raise RuntimeError('raw device is not the exact canonical block device')
    if Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() != SERIAL:
        raise RuntimeError('raw device serial differs')
    if _output('lsblk', '-bdn', '-o', 'SIZE', DEVICE) != str(PHYSICAL_BYTES):
        raise RuntimeError('raw physical device size differs')
    if _output('lsblk', '-nr', '-o', 'NAME', DEVICE) != 'nvme2n1':
        raise RuntimeError('raw device has partitions or dependent devices')
    if any(Path('/sys/class/block/nvme2n1/holders').iterdir()):
        raise RuntimeError('raw device has holders')
    outside_device([packet, *artifact_paths], identity.st_rdev)
    for command, problem in (
        (['findmnt', '-rn', '-S', DEVICE], 'raw device mounted'),
        (['sudo', '-n', 'fuser', DEVICE], 'raw device has open users'),
        (['pgrep', '-f', '(^|/)(ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|order_comparison|axiom-relational-mixed)( |$)'],
         'competing benchmark process'),
    ):
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if result.returncode != 1:
            # Preserve the refusing check's evidence in the failed receipt.
            detail = {'command': command, 'returncode': result.returncode,
                      'stdout': result.stdout.decode('utf-8', errors='replace'),
                      'stderr': result.stderr.decode('utf-8', errors='replace')}
            error = DeviceOpenUsersError if command[2:3] == ['fuser'] and result.returncode == 0 else RuntimeError
            raise error(problem + ' or check unavailable: ' + json.dumps(detail))
    if Path('/sys/class/block/nvme2n1/inflight').read_text().split() != ['0', '0']:
        raise RuntimeError('raw device has I/O in flight')
    mode = stat.S_IMODE(identity.st_mode)
    if identity.st_gid != 6 or (identity.st_uid, mode) not in ((0, 0o660), (os.getuid(), 0o600)):
        raise RuntimeError('raw device ownership/mode differs')
    return identity


def wait_after_format(packet, observe, evidence, state, receipt):
    """Let format-triggered probes drain, then require the full device guard.

    The checks before destruction remain immediate. Only an observed open user
    after our own format may settle; identity, mounts, competitors, unavailable
    checks and other failures are never retried. A persistent user still fails.
    """
    deadline = time.monotonic() + 30
    while True:
        try:
            return check_device(packet, observe, evidence)
        except DeviceOpenUsersError as error:
            state.setdefault('post_format_open_users', []).append(
                {'utc': builder.utc(), 'error': str(error)})
            builder.write_json(receipt, state)
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def verify_empty_catalog(catalog):
    expected_geometry = {'capacity_bytes': CAPACITY_BYTES, 'bank_bytes': 134_217_728,
                         'data_start_bytes': 269_484_032, 'unit_bytes': 1_048_576,
                         'unit_count': 2_096_895, 'epoch': 1, 'applied_frames': 1,
                         'active_bank': 0, 'valid_bank_heads': [True, False]}
    if any(catalog['info'].get(k) != value for k, value in expected_geometry.items()):
        raise RuntimeError('fresh pool geometry differs from the validated 2 TiB pool')
    root = {'id': 1, 'size': 0, 'directory': True, 'allocations': []}
    if catalog.get('nodes') != {'.': root} or catalog.get('allocated_bytes') != 0:
        raise RuntimeError('raw pool is not empty after format')


def _catalog(observe):
    deadline = time.monotonic() + 60
    while True:
        try:
            return observe.catalog()
        except AssertionError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def reset_pool(packet, phase, observe, formatter_manifest, lock):
    """Return an empty catalog; save pre-discard evidence and restore permissions.

    This is intentionally a whole-device lifecycle, with no preserve-namespace
    option. An existing phase receipt cannot be reused or overwritten.
    """
    if phase not in ('initial', 'pre-run', 'post-run'):
        raise ValueError('unknown raw reset phase')
    if Path('/proc/self/fd', str(lock.fileno())).resolve() != LOCK_PATH:
        raise RuntimeError('raw reset requires the established benchmark lock')
    fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    packet = Path(packet).resolve()
    manifest = verify_formatter(formatter_manifest)
    evidence = [formatter_manifest, manifest['binary']['path'], manifest['source']['path'],
                manifest['parent_build_manifest']['path'],
                *[item['path'] for item in manifest['inputs']]]
    original = check_device(packet, observe, evidence)
    receipt = packet / ('raw-reset-' + phase + '.json')
    if receipt.exists():
        raise RuntimeError('raw reset already attempted for this phase')
    commands = [
        ['sudo', '-n', 'blkdiscard', '--offset', '0', '--length', str(PHYSICAL_BYTES), DEVICE],
        ['sudo', '-n', manifest['binary']['path'], 'format-raw', DEVICE,
         '--confirm-destroy=' + DEVICE, '--capacity-bytes=' + str(CAPACITY_BYTES)],
    ]
    state = {'state': 'PREPARING', 'phase': phase, 'started_utc': builder.utc(),
             'device': DEVICE, 'serial': SERIAL, 'physical_discard_bytes': PHYSICAL_BYTES,
             'pool_capacity_bytes': CAPACITY_BYTES,
             'authority': 'User requires the entire raw NVMe cleared between runs; logs and reports remain elsewhere.',
             'formatter_manifest': str(Path(formatter_manifest).resolve()),
             'formatter_manifest_sha256': builder.digest(formatter_manifest),
             'commands': commands}
    with receipt.open('x') as stream:
        json.dump(state, stream, indent=2)
        stream.write('\n')
    changed = False
    after = None
    try:
        if (original.st_uid, stat.S_IMODE(original.st_mode)) != (os.getuid(), 0o600):
            subprocess.run(['sudo', '-n', 'chown', str(os.getuid()), DEVICE], check=True)
            changed = True
            subprocess.run(['sudo', '-n', 'chmod', '600', DEVICE], check=True)
        # A failed old catalog is evidence, not permission to retain an unusable
        # database. Exact device identity and exclusivity still gate destruction.
        try:
            before = _catalog(observe)
            builder.write_json(packet / ('catalog-before-' + phase + '-reset.json'), before)
            state['previous_nodes'] = len(before['nodes'])
            state['previous_allocated_bytes'] = before['allocated_bytes']
        except Exception as error:
            state['previous_catalog_error'] = repr(error)
        builder.write_json(receipt, state)
        check_device(packet, observe, evidence)
        for name, command in zip(('discard', 'format'), commands):
            with (packet / ('raw-' + phase + '-' + name + '.log')).open('x') as stream:
                subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)
            state[name + '_completed_utc'] = builder.utc()
            builder.write_json(receipt, state)
        wait_after_format(packet, observe, evidence, state, receipt)
        after = _catalog(observe)
        builder.write_json(packet / ('catalog-after-' + phase + '-reset.json'), after)
        verify_empty_catalog(after)
        state.update(state='PASS', empty_catalog_verified=True)
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        raise
    finally:
        if changed:
            owner = subprocess.run(['sudo', '-n', 'chown', f'{original.st_uid}:{original.st_gid}', DEVICE]).returncode
            mode = subprocess.run(['sudo', '-n', 'chmod', oct(stat.S_IMODE(original.st_mode))[2:], DEVICE]).returncode
            state['permission_restore'] = 'PASS' if owner == mode == 0 else 'FAILED'
            if owner or mode:
                state['state'] = 'FAILED'
        else:
            state['permission_restore'] = 'UNCHANGED'
        state['finished_utc'] = builder.utc()
        builder.write_json(receipt, state)
    if state['state'] != 'PASS':
        raise RuntimeError('raw reset permission restoration failed')
    return after
