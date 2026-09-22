#!/usr/bin/env python3
"""Read-only O_DIRECT descriptor evidence for the exact Bf-Tree process."""
import os
import pathlib
import stat
import subprocess
import time
from inspect_native_io import SnapshotRace, fd_flags, parse_alignment


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def snapshot(pid, start_ticks, binary, database, wal_backend='StdDirect', wal_enabled=True):
    require(wal_backend in ('Std', 'StdDirect'), 'unknown WAL backend')
    proc = pathlib.Path('/proc', str(pid))
    db = pathlib.Path(database)

    def identity():
        require((proc / 'stat').read_text().rsplit(') ', 1)[1].split()[19] == str(start_ticks)
                and (proc / 'exe').resolve() == pathlib.Path(binary).resolve(), 'native identity changed')

    identity()
    rows = []
    for entry in (proc / 'fd').iterdir():
        try:
            target = os.readlink(entry)
            if pathlib.Path(target.removesuffix(' (deleted)')).parent != db.parent:
                continue
            before = entry.stat()
            flags = fd_flags((proc / 'fdinfo' / entry.name).read_text())
            require(stat.S_ISREG(before.st_mode), 'non-file in native data directory')
            role = {str(db): 'data', str(db.with_suffix('.wal')): 'wal'}.get(target)
            require(role is not None, 'unexpected native workload file: ' + target)
            require(wal_enabled or role != 'wal', 'disabled WAL descriptor exists')
            expected_direct = role == 'data' or wal_backend == 'StdDirect'
            require(bool(flags & os.O_DIRECT) == expected_direct, 'incorrect ' + role + ' backend')
            require(before.st_size > 0 and before.st_size % 4096 == 0, 'empty/unaligned ' + role)
            checked = subprocess.run(['/usr/sbin/xfs_io', '-r', '-c', 'statx -r -m +dioalign', str(entry)],
                                     text=True, capture_output=True, timeout=5, check=True)
            alignment = parse_alignment(checked.stdout)
            after = entry.stat()
            if (before.st_dev, before.st_ino) != (after.st_dev, after.st_ino) or os.readlink(entry) != target:
                raise SnapshotRace('native descriptor reused')
            require(fd_flags((proc / 'fdinfo' / entry.name).read_text()) == flags, 'descriptor flags changed')
            rows.append(dict(fd=int(entry.name), path=target, role=role, flags=flags,
                             flags_octal=oct(flags), bytes=before.st_size,
                             allocated_bytes=before.st_blocks * 512, alignment=alignment))
        except FileNotFoundError as error:
            raise SnapshotRace('native descriptor closed') from error
    expected_roles = {'data', 'wal'} if wal_enabled else {'data'}
    require({row['role'] for row in rows} == expected_roles, 'missing data/WAL descriptor')
    require(wal_enabled or not db.with_suffix('.wal').exists(), 'disabled WAL file exists')
    mappings = [line for line in (proc / 'maps').read_text().splitlines() if str(db.parent) + '/' in line]
    require(not mappings, 'database mapped through the page cache')
    identity()
    return dict(validation='PASS', scope='DESCRIPTOR_SNAPSHOT_ONLY', wal_backend=wal_backend,
                wal_enabled=wal_enabled,
                pid=pid, start_ticks=start_ticks,
                binary=str(binary), database=str(db), descriptors=rows, mappings=mappings,
                captured_utc=time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
                method='proc fdinfo/maps and statx only; no payload reads')
