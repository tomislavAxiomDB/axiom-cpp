#!/usr/bin/env python3
"""Retire six enumerated inactive database WAL files, preserving their evidence."""
import datetime
import fcntl
import hashlib
import json
from pathlib import Path
import subprocess

R = Path(__file__).resolve().parent
plan = json.loads((R / 'rocks-scratch-retirement-plan.json').read_text())
receipt = R / 'rocks-scratch-retirement-receipt.json'
assert not receipt.exists(), 'retirement already recorded'

def save(value):
    value['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    receipt.write_text(json.dumps(value, indent=2) + '\n')

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    paths = []
    for entry in plan['entries']:
        p = Path(entry['path'])
        assert p.name == 'database.wal' and p.parent.parent == Path('/mnt/nvme1')
        assert p.parent.name.startswith(('axiom-bftree-screen.', 'axiom-bftree-tuning.'))
        assert p.is_file() and not p.is_symlink() and list(p.parent.iterdir()) == [p]
        st = p.stat()
        assert {'device': st.st_dev, 'inode': st.st_ino, 'bytes': st.st_size,
                'mtime_ns': st.st_mtime_ns, 'allocated_bytes': st.st_blocks * 512} == entry['stat']
        with p.open('rb') as f:
            first = f.read(1 << 20)
            f.seek(max(0, st.st_size - (1 << 20)))
            last = f.read(1 << 20)
        assert hashlib.sha256(first).hexdigest() == entry['first_mib_sha256']
        assert hashlib.sha256(last).hexdigest() == entry['last_mib_sha256']
        for evidence, sha in entry['evidence'].items():
            assert hashlib.sha256(Path(evidence).read_bytes()).hexdigest() == sha, evidence
        status = entry['status']
        assert status['state'] in ('STOPPED', 'EXITED', 'COMPLETED')
        output = subprocess.run(['systemctl', 'show', status['unit'], '-p', 'MainPID',
                                 '-p', 'ActiveState'], capture_output=True, text=True)
        assert 'MainPID=0' in output.stdout and ('ActiveState=inactive' in output.stdout or
                                               'ActiveState=failed' in output.stdout), output.stdout
        paths.append(p)
    opened = subprocess.run(['sudo', '-n', 'fuser', *map(str, paths)], capture_output=True, text=True)
    assert opened.returncode == 1 and not opened.stdout.strip(), opened.stdout + opened.stderr
    result = {'state': 'RETIRING', 'plan': str(R / 'rocks-scratch-retirement-plan.json'),
              'removed': [], 'preserved': 'All source, profiles, logs, results, pool images and current Axiom databases'}
    save(result)
    for p in paths:
        # Revalidate identity immediately before unlinking this exact data file.
        entry = next(e for e in plan['entries'] if e['path'] == str(p))
        st = p.stat()
        assert (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns) == (
            entry['stat']['device'], entry['stat']['inode'], entry['stat']['bytes'], entry['stat']['mtime_ns'])
        p.unlink()
        result['removed'].append(str(p))
        save(result)
    result.update(state='COMPLETE', reclaimed_bytes=plan['reclaimable_bytes'])
    save(result)
    print(json.dumps(result, indent=2))
