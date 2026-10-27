#!/usr/bin/env python3
"""Verify an already successful deletion; never repeat the deletion operation."""
import datetime
import fcntl
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys

sys.dont_write_bytecode = True
from followup_guards import digest, read, require_gone, validate_tx_plan

F = Path(__file__).resolve().parent
P = F / 'tx'
D = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
C = Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')
DEVICE = '/dev/nvme2n1'
NAMESPACE = 'axiom-durable-tx-v32.20261023'

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    state = read(P / 'run-status.json')
    assert state['state'] == state['permission_restore'] == 'PASS' and state['returncode'] == 0
    assert state['unit'] == 'axiom-ycsb-eval-relational-durable-v32.service'
    assert subprocess.check_output(['systemctl', '--user', 'show', state['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
    require_gone(state)
    validate_tx_plan()
    assert read(P / 'summary.json')['state'] == 'PASS'
    assert json.loads((P / 'validation.log').read_text())['status'] == 'PASS'
    archive = read(P / 'archive.json')
    assert archive['state'] == 'VERIFIED' and digest(archive['archive']) == archive['sha256']
    failed = read(P / 'cleanup-final.json')
    assert failed['state'] == 'FAILED' and failed['permission_restore'] == 'PASS'
    assert not (P / 'cleanup-first-attempt.json').exists()
    shutil.copy2(P / 'cleanup-final.json', P / 'cleanup-first-attempt.json')
    deleted = json.loads((P / 'delete.log').read_text())
    manifest = read(P / 'delete-manifest.json')
    assert deleted['status'] == 'PASS' and deleted['namespace'] == NAMESPACE
    assert manifest['confirm_namespace'] == NAMESPACE
    assert deleted['removed_entries'] == len(manifest['entries']) == 12449
    assert subprocess.run(['sudo', '-n', 'fuser', DEVICE], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 1
    before_stat = os.stat(DEVICE)
    assert (before_stat.st_uid, before_stat.st_gid, stat.S_IMODE(before_stat.st_mode)) == (0, 6, 0o660)
    # The root subprocess only reads the device. Existing ownership/mode stays intact.
    code = '''import sys,json
sys.dont_write_bytecode=True
sys.path.insert(0, '/mnt/nvme1/axiom-pressure-service.20261020/pipeline-profile-v32/followups')
import run_e
print(json.dumps(run_e.idle_catalog()))
'''
    checked = subprocess.run(['sudo', '-n', '/usr/bin/python3', '-c', code], text=True, capture_output=True, check=True, timeout=60)
    after = json.loads(checked.stdout)
    expected = read(P / 'catalog-before.json')
    assert not any(n == NAMESPACE or n.startswith(NAMESPACE + '/') for n in after['nodes'])
    assert after['nodes'] == expected['nodes']
    assert after['allocated_bytes'] == expected['allocated_bytes'] == 184707710976
    assert len(after['nodes']) == 5905
    current_stat = os.stat(DEVICE)
    assert (current_stat.st_uid, current_stat.st_gid, stat.S_IMODE(current_stat.st_mode)) == (0, 6, 0o660)
    utc = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (P / 'catalog-retired-verified.json').write_text(json.dumps(after, indent=2) + '\n')
    deletion = {'state': 'PASS', 'namespace': NAMESPACE, 'removed_entries': deleted['removed_entries'],
                'other_files_unchanged': True, 'archive': archive,
                'verification': 'Independent read-only catalog verification after successful helper; no deletion repeated.',
                'first_attempt': str(P / 'cleanup-first-attempt.json'), 'utc': utc}
    (P / 'deletion.json').write_text(json.dumps(deletion, indent=2) + '\n')
    final = {'state': 'PASS', 'namespace': NAMESPACE, 'archive': archive, 'retained_entries': 5905,
             'retained_allocated_bytes': 184707710976, 'other_files_unchanged': True,
             'permission_restore': 'PASS', 'finished_utc': utc,
             'verification_recovery': deletion['verification'], 'first_attempt': deletion['first_attempt']}
    (P / 'cleanup-final.json').write_text(json.dumps(final, indent=2) + '\n')
    for destination in (C, D):
        for name in ('cleanup-first-attempt.json', 'deletion.json', 'cleanup-final.json', 'summary.json'):
            shutil.copy2(P / name, destination / ('relational-durable-v32-' + name))
        shutil.copy2(Path(__file__), destination / 'recover_tx_v32_cleanup_verification.py')
    print(json.dumps(final, indent=2))
