"""The established, first-2-TiB raw benchmark lifecycle; never whole-device trim.

Derived from the completed x9lk3szy runner. Call only while holding the campaign
flock, after both binaries pass configuration preflight. Dry checking performs
no device reads/writes, permission changes, discard, or format.
"""
import hashlib
import json
from pathlib import Path
import subprocess
import time

from run_batch_cases import save, utc

RAW = '/dev/nvme2n1'
SERIAL = 'AWS648C7147E0B6DA632'
CAPACITY = 2199023255552
PREDECESSOR = Path('/mnt/nvme1/axiom-snapshot-range-probe.20261006.lhsmc3e5')
STUDY = Path('/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm')
FORMATTER = STUDY / 'bin/axiom-storage'


def output(*command):
    return subprocess.check_output(command, text=True).strip()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def require(condition, message):
    if not condition:
        raise RuntimeError('raw lifecycle refused: ' + message)


def identity_idle():
    require(Path(RAW).resolve() == Path(RAW) and not Path(RAW).is_symlink(), 'device path')
    require(output('lsblk', '-dn', '-o', 'SERIAL', RAW) == SERIAL, 'device serial')
    require(output('lsblk', '-bdn', '-o', 'SIZE', RAW) == '3750000000000', 'device capacity')
    require(output('lsblk', '-nr', '-o', 'NAME', RAW) == 'nvme2n1', 'partitioned device')
    for command, message in [(['findmnt', '-rn', '-S', RAW], 'device mounted'),
                             (['sudo', '-n', 'fuser', RAW], 'device open'),
                             (['pgrep', '-f', '(^|/)(ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|axiom-snapshot-reads|rocksdb-snapshot-reads|axiom-relational-mixed|rocksdb-relational-mixed)( |$)'], 'competing workload')]:
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        require(result.returncode == 1, message + ' or check unavailable')
    require(not any(Path('/sys/class/block/nvme2n1/holders').iterdir()), 'device holders')
    require(Path('/sys/class/block/nvme2n1/inflight').read_text().split() == ['0', '0'], 'device I/O in flight')


def check():
    identity_idle()
    require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'original permissions')
    # Bind replacement to the last actual owner of the retained post-v2 pool,
    # rather than the historical run that originally established its settings.
    require(not (PREDECESSOR / 'database-replaced.json').exists(), 'predecessor already replaced')
    prior = json.loads((PREDECESSOR / 'status.json').read_text())
    expected = {'unit': 'axiom-ycsb-eval-static-range-probe-lhsmc3e5.service',
                'service_pid': 2885410, 'native_pid': 2885444, 'native_start_ticks': '168691385',
                'state': 'PASS', 'returncode': 0, 'permission_restore': 'PASS'}
    require(all(prior.get(key) == value for key, value in expected.items()), 'predecessor identity/completion')
    tracked = fields(PREDECESSOR / 'tracked-service.status')
    require(tracked.get('unit') == prior['unit'] and tracked.get('service_pid') == str(prior['service_pid']) and
            tracked.get('state') == 'EXITED', 'predecessor tracked identity')
    require(not Path('/proc/' + str(prior['service_pid'])).exists() and
            not Path('/proc/' + str(prior['native_pid'])).exists(), 'predecessor processes')
    require(output('systemctl', '--user', 'show', prior['unit'], '-p', 'MainPID', '--value') == '0', 'predecessor PID')
    require(output('systemctl', '--user', 'show', prior['unit'], '-p', 'ActiveState', '--value') == 'inactive', 'predecessor active')
    validation = json.loads((PREDECESSOR / 'read-bound-validation.json').read_text())
    results_sha = hashlib.sha256((PREDECESSOR / 'output.jsonl').read_bytes()).hexdigest()
    require(validation['status'] == 'PASS' and results_sha == validation['native_output_sha256'],
            'predecessor preserved validation')
    subprocess.run(['sha256sum', '--check', '--quiet', 'provenance/binaries.sha256'], cwd=STUDY, check=True)
    return {'predecessor': str(PREDECESSOR), 'predecessor_status': expected,
            'device': RAW, 'serial': SERIAL, 'capacity_bytes': CAPACITY,
            'predecessor_results_sha256': results_sha,
            'formatter_sha256': hashlib.sha256(FORMATTER.read_bytes()).hexdigest(),
            'commands': [['sudo', '-n', 'blkdiscard', '--offset', '0', '--length', str(CAPACITY), RAW],
                         ['sudo', '-n', str(FORMATTER), 'format-raw', RAW,
                          '--confirm-destroy=' + RAW, '--capacity-bytes=' + str(CAPACITY)]]}


def prepare(root):
    path = root / 'raw-lifecycle.json'
    require(not path.exists(), 'preparation already attempted')
    state = check()
    state.update(state='PREPARING', started_utc=utc())
    save(path, state)
    # Consume this exact predecessor once. A failed preparation requires an
    # explicit recovery decision; it cannot silently reuse a stale receipt.
    with (PREDECESSOR / 'database-replaced.json').open('x') as receipt:
        json.dump({'replacement_packet': str(root), 'started_utc': state['started_utc'],
                   'authority': 'Authorized aggregate 1B comparison; standing disposable benchmark database permission',
                   'preserved_output_sha256': state['predecessor_results_sha256']}, receipt, indent=2)
        receipt.write('\n')
    for name, command in zip(('discard', 'format'), state['commands']):
        with (root / ('raw-' + name + '.log')).open('x') as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
        state[name + '_completed_utc'] = utc()
        save(path, state)
    identity_idle()
    subprocess.run(['sudo', '-n', 'chown', 'ubuntu:ubuntu', RAW], check=True)
    subprocess.run(['sudo', '-n', 'chmod', '0600', RAW], check=True)
    state['permission_changed'] = True
    save(path, state)
    header = output('od', '--endian=little', '-An', '-v', '-tu8', '-w8', '-N48', RAW).split()
    require(header == ['3552301408156735553', '2', str(CAPACITY), '134217728', '269484032', '1048576'], 'fresh pool header')
    frame = output('od', '--endian=little', '-An', '-v', '-tu8', '-w8', '-j4104', '-N32', RAW).split()
    root_record = output('od', '--endian=little', '-An', '-v', '-tu8', '-w8', '-j8192', '-N56', RAW).split()
    require(frame == ['1', '0', '57', '1'] and root_record == ['1', '1', '1', '0', '1', '1', '0'], 'fresh catalog')
    for offset in ('12288', '134221824'):
        require(output('od', '--endian=little', '-An', '-tu8', '-j' + offset, '-N8', RAW) == '0', 'fresh journal')
    time.sleep(30)
    time.sleep(30)
    identity_idle()
    state.update(state='PREPARED', finished_utc=utc())
    save(path, state)


def restore(root):
    path = root / 'raw-lifecycle.json'
    if not path.exists():
        return
    state = json.loads(path.read_text())
    identity_idle()
    subprocess.run(['sudo', '-n', 'chown', 'root:disk', RAW], check=True)
    subprocess.run(['sudo', '-n', 'chmod', '0660', RAW], check=True)
    require(output('stat', '-c', '%U:%G %a', RAW) == 'root:disk 660', 'permission restoration')
    state.update(permission_restore='PASS', permission_restore_utc=utc())
    save(path, state)
