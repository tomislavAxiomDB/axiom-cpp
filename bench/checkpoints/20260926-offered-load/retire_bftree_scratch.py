#!/usr/bin/env python3
"""Retire exactly two DB/WAL files from the inspected user-stoppedSept21 trial."""
import fcntl
import hashlib
import json
import pathlib
import subprocess
import tempfile

RESULT = pathlib.Path('/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/runs/A')
DATA = pathlib.Path('/mnt/nvme1/axiom-bftree-5b-pg7e3vdx-A.nqy3ru6w')
FILES = [DATA / 'database', DATA / 'database.wal']


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def main():
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        assert subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench']).returncode == 1
        fields = dict(s.split('=', 1) for s in (RESULT / 'tracked-service.status').read_text().splitlines() if '=' in s)
        assert fields['state'] == 'STOPPED' and fields['validation'] == 'INCOMPLETE_NOT_A_SCORE'
        assert fields['stop_request_utc'] == '2026-09-21T16:05:38Z' and fields['stop_receipt_consumed'] == 'true'
        assert fields['database'] == str(FILES[0])
        assert subprocess.check_output(['systemctl', 'show', fields['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
        for name in ('service', 'wrapper', 'ycsb'):
            stat = pathlib.Path('/proc', fields[name + '_pid'], 'stat')
            if stat.exists():
                assert stat.read_text().rsplit(') ', 1)[1].split()[19] != fields[name + '_start_ticks'], 'original process alive'
        assert subprocess.check_output(['lsblk', '-dn', '-o', 'SERIAL', '/dev/nvme1n1'], text=True).strip() == 'AWS22D22BE5C29CCA82A'
        assert subprocess.check_output(['findmnt', '--mountpoint', '/mnt/nvme1', '-nr', '-o', 'SOURCE'], text=True).strip() == '/dev/nvme1n1'
        spec = json.loads((RESULT / 'spec.json').read_text())
        assert DATA.resolve() == DATA and not DATA.is_symlink()
        assert DATA.stat().st_ino == spec['scratch_inode'] and DATA.stat().st_dev == spec['scratch_device']
        assert sorted(DATA.iterdir()) == FILES
        for file in FILES:
            assert file.is_file() and not file.is_symlink() and file.resolve() == file
        probe = subprocess.run(['sudo', '-n', 'fuser', *map(str, FILES)], capture_output=True)
        assert probe.returncode == 1 and not probe.stdout.strip() and not probe.stderr.strip(), 'open file or probe error'
        evidence = {str(p): digest(p) for p in RESULT.iterdir() if p.is_file()}
        root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-offered-retired-bftree.20260926.', dir='/home/ubuntu'))
        receipt = dict(state='VALIDATED_BEFORE_DELETE', result=str(RESULT),
                       authorization='standing user permission to delete database files, preserve logs/results',
                       files=[dict(path=str(p), bytes=p.stat().st_size) for p in FILES],
                       preserved_artifact_sha256=evidence)
        (root / 'receipt.json').write_text(json.dumps(receipt, indent=2) + '\n')
        for file in FILES:
            file.unlink()
        assert evidence == {str(p): digest(p) for p in RESULT.iterdir() if p.is_file()}
        receipt.update(state='REMOVED', recoverable=False, results_logs_preserved=True)
        (root / 'receipt.json').write_text(json.dumps(receipt, indent=2) + '\n')
        print(root / 'receipt.json', flush=True)


if __name__ == '__main__':
    main()
