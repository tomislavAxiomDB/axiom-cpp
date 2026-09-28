#!/usr/bin/env python3
"""Retire one exact completed, metadata-archived Rocks scratch DB, never results."""
import fcntl
import json
import pathlib
import shutil
import subprocess
import sys
import build_phases
from check_phase_predecessor import fields

OLD = pathlib.Path('/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S')
DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.rocks-M1.f17sZw7S/db')


def main(receipt):
    build_phases.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build_phases.no_measurement()
        assert not receipt.exists()
        s = fields(OLD / 'tracked-service.status')
        owner = fields(DATA.parent / 'owner.env')
        assert s['state'] == 'EXITED' and s['exit'] == '0' and s['validation'] == 'PASS'
        assert owner['result_dir'] == str(OLD) and owner['unit'] == s['unit'] and owner['data_dir'] == str(DATA)
        assert DATA.is_dir() and not DATA.is_symlink() and DATA.resolve() == DATA
        assert subprocess.check_output(['findmnt', '--mountpoint', '/mnt/nvme1', '-nr', '-o', 'SOURCE'], text=True).strip() == '/dev/nvme1n1'
        assert subprocess.check_output(['lsblk', '-dn', '-o', 'SERIAL', '/dev/nvme1n1'], text=True).strip() == 'AWS22D22BE5C29CCA82A'
        for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
            assert not pathlib.Path('/proc', s[key]).exists()
        assert subprocess.check_output(['systemctl', '--user', 'show', s['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
        subprocess.run(['sha256sum', '-c', 'completed-results.sha256'], cwd=OLD, check=True)
        archive = OLD / 'rocks-metadata.tar.zst'
        assert archive.is_file() and archive.stat().st_size > 0
        subprocess.run(['tar', '-tf', str(archive)], stdout=subprocess.DEVNULL, check=True)
        # Inspect every material file for open users before removal. No glob or
        # environment variable chooses the destructive target.
        entries = list(DATA.iterdir())
        assert entries and all(p.is_file() and not p.is_symlink() for p in entries)
        for i in range(0, len(entries), 100):
            probe = subprocess.run(['sudo', '-n', 'fuser', *map(str, entries[i:i+100])],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            assert probe.returncode == 1 and not probe.stdout.strip() and not probe.stderr.strip(), \
                'open database file or fuser error'
        evidence = dict(target=str(DATA), result_dir=str(OLD), owner=owner,
                        metadata_archive_sha256=build_phases.digest(archive),
                        files=len(entries), bytes=sum(p.stat().st_size for p in entries),
                        authorization='standing user permission to delete DB files, never logs/results')
        receipt.write_text(json.dumps({**evidence, 'state': 'VALIDATED_BEFORE_DELETE'}, indent=2))
        shutil.rmtree(DATA)
        receipt.write_text(json.dumps({**evidence, 'state': 'REMOVED', 'recoverable': False,
                                       'all_result_artifacts_retained': True}, indent=2))


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]).resolve())
