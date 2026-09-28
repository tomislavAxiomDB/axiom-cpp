#!/usr/bin/env python3
"""Defer only identity-checked Python coordinators; never signal a DB process."""
import argparse
import datetime
import json
import os
import pathlib
import signal
import subprocess
import tempfile
import time

BASE = pathlib.Path('/home/ubuntu')
WORKERS = BASE / 'axiom-offered-workers.20260926.qkfq2w78'
CURRENT = WORKERS / 'w32-m1.w32-m1-qkfq2w78/runs/rocks-w32-m1-qkfq2w78'
SPECS = (
    ('axiom-missing-gets.20260926.hupxcxe5', 'axiom-ycsb-missing-gets-hupxcxe5.service', 437423,
     'missing_campaign.py', 'WAITING_FOR_SCAN_FRONTIER'),
    ('axiom-scan-frontier.20260926.wycutoc4', 'axiom-ycsb-scan-frontier-wycutoc4.service', 423334,
     'scan_frontier.py', 'WAITING_FOR_VARIABLE_RECORDS'),
    ('axiom-variable-records.20260926.pnlth5cv', 'axiom-ycsb-variable-records-pnlth5cv.service', 415463,
     'variable_campaign.py', 'WAITING_FOR_CACHE_FRONTIER'),
    ('axiom-cache-frontier.20260926.mrcqggdj', 'axiom-ycsb-cache-frontier-mrcqggdj.service', 388905,
     'frontier_campaign.py', 'WAITING_FOR_WORKER_SWEEP'),
    (WORKERS.name, 'axiom-ycsb-offered-workers-qkfq2w78.service', 331352,
     'worker_campaign.py', 'RUNNING'),
)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def save(path, value):
    with path.open('x') as out:
        json.dump(value, out, indent=2); out.write('\n')


def inspect(spec):
    name, unit, pid, script, expected = spec
    root = BASE / name
    state = json.loads((root / 'status.json').read_text())
    assert state['state'] == expected, (root, state)
    if root == WORKERS:
        assert state['active']['root'] == str(CURRENT), 'worker advanced: re-resolve scope'
    else:
        assert state['no_benchmark_started'] and state['no_device_lock']
    raw = subprocess.check_output(['systemctl', '--user', 'show', unit,
        '-p', 'MainPID', '-p', 'ControlGroup', '-p', 'Restart', '-p', 'ActiveState'], text=True)
    props = dict(line.split('=', 1) for line in raw.splitlines())
    assert props['MainPID'] == str(pid) and props['Restart'] == 'no' and props['ActiveState'] == 'active'
    group = pathlib.Path('/sys/fs/cgroup') / props['ControlGroup'].lstrip('/')
    members = set((group / 'cgroup.procs').read_text().split())
    assert members == {str(pid)}, ('coordinator group contains another process', members)
    proc = pathlib.Path('/proc') / str(pid)
    args = proc.joinpath('cmdline').read_bytes().rstrip(b'\0').split(b'\0')
    assert args == [b'/usr/bin/python3', b'-B', str(root / script).encode(), b'--continue', str(root).encode()]
    ticks = proc.joinpath('stat').read_text().rsplit(') ', 1)[1].split()[19]
    return dict(root=str(root), unit=unit, pid=pid, start_ticks=ticks, previous_status=state)


def main(execute):
    # Resolve every target before any action. The active DB has its own service.
    identities = [inspect(spec) for spec in SPECS]
    tracked = dict(line.split('=', 1) for line in (CURRENT / 'tracked-service.status').read_text().splitlines()
                   if '=' in line)
    native = int(tracked['ycsb_pid'])
    native_ticks = pathlib.Path(f'/proc/{native}/stat').read_text().rsplit(') ', 1)[1].split()[19]
    assert native_ticks == tracked['ycsb_start_ticks']
    assert native not in [item['pid'] for item in identities]
    if not execute:
        print(json.dumps(dict(checked=identities, untouched_native=native), indent=2)); return
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-mixgraph-priority.20260926.', dir=BASE))
    save(root / 'authorization.json', dict(utc=utc(), reason='User prioritizes MixGraph over cache/ablation sweeps',
        scope='stop coordinator-only admission, preserve active Rocks32 mixed and every artifact',
        active_run=str(CURRENT), active_identity=tracked, coordinators=identities,
        parent_evaluation_complete=False))
    for spec, identity in zip(SPECS, identities):
        fd = os.pidfd_open(identity['pid'])
        try:
            assert inspect(spec) == identity, 'coordinator identity/state changed'
            signal.pidfd_send_signal(fd, signal.SIGTERM)
        finally:
            os.close(fd)
        deadline = time.monotonic() + 10
        while pathlib.Path('/proc', str(identity['pid'])).exists():
            assert time.monotonic() < deadline, 'coordinator did not exit; no escalation'
            time.sleep(.05)
        save(root / (pathlib.Path(identity['root']).name + '.json'),
             dict(**identity, state='DEFERRED_FOR_MIXGRAPH', utc=utc(), database_signalled=False))
    assert pathlib.Path(f'/proc/{native}/stat').read_text().rsplit(') ', 1)[1].split()[19] == native_ticks
    save(root / 'result.json', dict(state='COORDINATORS_DEFERRED', utc=utc(),
        untouched_active_run=str(CURRENT), untouched_native=native,
        artifacts_removed=False, remaining_worker_trials=7, remaining_successor_trials=39,
        mixgraph_implementation_and_qualification_required=True))
    print(root, flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--execute', action='store_true')
    main(parser.parse_args().execute)
