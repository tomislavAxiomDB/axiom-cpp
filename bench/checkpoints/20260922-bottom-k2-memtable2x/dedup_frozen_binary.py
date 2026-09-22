#!/usr/bin/env python3
"""Reclaim a byte-identical completed-run binary copy, retaining both paths."""
import hashlib
import os
import pathlib
import stat
import subprocess

SOURCE = pathlib.Path('/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju/ycsb')
TARGET = pathlib.Path('/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk/ycsb')
EXPECTED = '880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    for path in (SOURCE, TARGET):
        assert stat.S_ISREG(path.lstat().st_mode), 'not a regular nonsymlink binary'
        assert digest(path) == EXPECTED, 'binary differs; refuse replacement'
        root = path.parent
        status = dict(line.split('=', 1) for line in
                      (root / 'tracked-service.status').read_text().splitlines() if '=' in line)
        assert all(status[k] == v for k, v in
                   dict(state='EXITED', exit='0', validation='PASS', permission_restore='PASS').items())
        for key in ('service_pid', 'ycsb_pid'):
            assert not pathlib.Path('/proc', status[key]).exists(), 'recorded process still exists'
        assert subprocess.check_output(['systemctl', '--user', 'show', status['unit'],
            '-p', 'MainPID', '--value'], text=True).strip() == '0'
        subprocess.run(['sha256sum', '-c', 'input.sha256', 'manifest.sha256',
                        'completed-results.sha256'], cwd=root, check=True,
                       stdout=subprocess.DEVNULL)
    a, b = SOURCE.stat(), TARGET.stat()
    assert (a.st_dev, a.st_size, a.st_mode, a.st_uid, a.st_gid, a.st_mtime_ns) == (
        b.st_dev, b.st_size, b.st_mode, b.st_uid, b.st_gid, b.st_mtime_ns), 'metadata mismatch'
    if os.path.samefile(SOURCE, TARGET):
        print('Already deduplicated; both paths and bytes preserved.')
        return
    temporary = TARGET.with_name('ycsb.dedup-pending')
    assert not temporary.exists(), 'unexpected staging file'
    os.link(SOURCE, temporary)
    assert digest(temporary) == EXPECTED
    os.replace(temporary, TARGET)
    assert os.path.samefile(SOURCE, TARGET) and digest(TARGET) == EXPECTED
    print(f'Deduplicated {b.st_blocks * 512} allocated bytes; both frozen paths/checksums preserved.')


if __name__ == '__main__':
    main()
