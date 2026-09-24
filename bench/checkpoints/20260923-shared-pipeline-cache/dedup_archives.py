#!/usr/bin/env python3
"""Space-only dedup of explicitly identified immutable, byte-identical artifacts.

Every pathname/content remains; never targets a build tree, database, or log.
"""
import hashlib
import json
import os
import pathlib
import stat
import subprocess
import uuid

ROOT = pathlib.Path('/home/ubuntu')
GROUPS = {
    'b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652': [
        'axiom-flush-workspace-64x.20260923.4qjz_rki/ycsb',
        'axiom-flush-workspace-32x.20260923.2ehnuwwy/ycsb',
        'axiom-fpr-1x-half.20260923.qqjfpyrg/ycsb',
        'axiom-fpr-1x-quarter.20260923.c04qm3jo/ycsb'],
    '163c827113c2a10a98b1d28e48a619fc0040d1d868ddddef7d23bdbb43611900': [
        'axiom-bftree-screen.20260921.cukjr15s/ycsb',
        'axiom-bftree-screen.20260921.pm3b8l16/ycsb',
        'axiom-bftree-screen.20260921.j8uuteic/ycsb',
        'axiom-bftree-screen.20260921.5hebwpac/ycsb',
        'axiom-bftree-screen.20260921.q4b1atjw/ycsb',
        'axiom-bftree-screen.20260921.vhj2a30u/ycsb',
        'axiom-bftree-screen.20260921.pl4eu29x/ycsb',
        'axiom-bftree-tuning.20260921.2yw_r9rn/ycsb'],
    '2dfbb88b2d4048510212484165891d0e2815b7d41da3af8390bea09f72f9fdc4': [
        'axiom-bftree-trial.20260921.fbece817/ycsb',
        'axiom-bftree-trial.20260921.022zxhgi/ycsb',
        'axiom-bftree-pilot.20260921.k5gd2r8i/ycsb',
        'axiom-bftree-trial.20260921.al0b8fdh/ycsb',
        'axiom-bftree-trial.20260921.1cezrleo/ycsb',
        'axiom-bftree-trial.20260921.ar5hopwu/ycsb'],
    '9ebb3a17340d17aa519a77c3bf2c68ec26c9a1fb8f0b26722d65948017b3af26': [
        'axiom-flush-workspace-64x.20260923.4qjz_rki/source.tar.gz',
        'axiom-flush-workspace-32x.20260923.2ehnuwwy/source.tar.gz',
        'axiom-fpr-1x-half.20260923.qqjfpyrg/source.tar.gz'],
    '5efd86e56c8036838de29dd7da9873b5b468528333507da918f87c45f5cf05cf': [
        'axiom-bftree-pilot.20260921.i5hhszjc/ycsb',
        'axiom-bftree-pilot.20260921.xnzc3_yr/ycsb'],
}


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


if __name__ == '__main__':
    active = subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench'], capture_output=True)
    assert active.returncode == 1, 'benchmark active or process check failed'
    plan = []
    for sha, names in GROUPS.items():
        paths = [ROOT / name for name in names]
        first = paths[0].stat()
        for path in paths:
            s = path.lstat()
            assert path.resolve() == path and stat.S_ISREG(s.st_mode)
            assert (s.st_dev, s.st_uid, s.st_gid, s.st_mode, s.st_size) == (
                first.st_dev, first.st_uid, first.st_gid, first.st_mode, first.st_size)
            assert digest(path) == sha
        for path in paths[1:]:
            if path.stat().st_ino != first.st_ino:
                plan.append((paths[0], path, sha, path.stat().st_ino))
    for source, destination, sha, old_inode in plan:
        assert destination.stat().st_ino == old_inode and digest(destination) == sha
        temporary = destination.with_name('.archive-dedup-' + uuid.uuid4().hex)
        os.link(source, temporary)
        os.replace(temporary, destination)
        assert digest(destination) == sha and destination.stat().st_ino == source.stat().st_ino
        print(json.dumps(dict(source=str(source), retained_path=str(destination), sha256=sha,
                              old_inode=old_inode, new_inode=source.stat().st_ino)), flush=True)
