#!/usr/bin/env python3
"""Finish/report v9 E, then implement the missing sibling coalescence choice.

Only the agent-owned future-work coordinator is replaced. This is NOT a user
benchmark-stop request: the active frozen E process, data and results stay put.
"""
import argparse
import datetime
import json
import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260924-relative-sizing')
E = pathlib.Path('/home/ubuntu/axiom-pressure-e-5b.20260924.jg62m5p4')
OLD = pathlib.Path('/home/ubuntu/axiom-pressure-followup.20260924.ea_dgn2m')
UNIT = 'axiom-ycsb-eval-static-pressure-followup-ea-dgn2m.service'
EUNIT = 'axiom-ycsb-eval-static-pressure-e-5b-jg62m5p4.service'
sys.path.insert(0, str(HERE)); sys.path.insert(0, str(E))
import pressure_endpoint as candidate
from shared_followup import publish
require, support = candidate.require, candidate.support


def ticks(pid):
    return pathlib.Path('/proc', str(pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]


def measured_identity():
    require(support.live(EUNIT) == dict(MainPID='2967719', ActiveState='active'), 'E service changed')
    status = support.fields(E/'tracked-service.status')
    for key, value in dict(unit=EUNIT, service_pid='2967719', service_start_ticks='69053023',
        ycsb_pid='2967954', ycsb_start_ticks='69059510', started_utc='2026-09-24T20:02:08Z').items():
        require(status.get(key) == value, 'E identity changed: '+key)
    require(ticks(2967719) == '69053023' and ticks(2967954) == '69059510', 'E PID reuse')
    for pid in (2967719, 2967954):
        require(EUNIT in pathlib.Path('/proc', str(pid), 'cgroup').read_text(), 'E ownership changed')
    return status


def retarget():
    before = measured_identity()
    require(support.live(UNIT) == dict(MainPID='2966545', ActiveState='active') and
        ticks(2966545) == '69037956', 'coordinator identity changed')
    cg = pathlib.Path('/proc/2966545/cgroup').read_text()
    require(UNIT in cg and EUNIT not in cg, 'coordinator shares benchmark ownership')
    cmd = pathlib.Path('/proc/2966545/cmdline').read_bytes().split(b'\0')
    require(cmd[:6] == [b'/usr/bin/python3', b'-B',
        b'/home/ubuntu/axiom-pressure-e-qualify.20260924.popp276t/pressure_endpoint.py',
        b'--continue', str(OLD).encode(), b'/home/ubuntu/axiom-pressure-e-qualify.20260924.popp276t'],
        'not the exact future-work coordinator')
    previous = json.loads((OLD/'status.json').read_text())
    require(previous['state'] == 'FULL_RUNNING' and previous['successor']['root'] == str(E),
        'coordinator advanced; this script cannot terminate it')
    receipt = OLD/'retargeting.json'
    require(not receipt.exists(), 'retarget already recorded')
    value = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        reason='Runtime stalls fixed; persistent extra scan cursors need same-tier candidate before full mixed',
        scope='agent-owned future-work coordinator only; no benchmark stop',
        coordinator_pid=2966545, coordinator_start_ticks='69037956',
        previous=previous, measured_before=before)
    with receipt.open('x') as out: json.dump(value, out, indent=2)
    fd = os.pidfd_open(2966545)
    try:
        require(ticks(2966545) == '69037956', 'coordinator PID changed before signal')
        signal.pidfd_send_signal(fd, signal.SIGTERM)
    finally: os.close(fd)
    deadline = time.monotonic()+15
    while support.live(UNIT)['ActiveState'] in ('active', 'activating', 'deactivating'):
        require(time.monotonic() < deadline, 'coordinator exit not confirmed')
        time.sleep(.1)
    measured_identity()
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-runtime-report.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-runtime-report-'+root.name.rsplit('.',1)[1].replace('_','-')+'.service'
    argv = ['systemd-run','--user','--quiet','--collect','--unit='+unit,
        '--property=Type=exec','--property=KillMode=control-group', sys.executable, '-B',
        str(HERE/'retarget_runtime_followup.py'), '--report-only', str(root)]
    (root/'launch.json').write_text(json.dumps(dict(unit=unit, root=str(root), measured=str(E),
        argv=argv, no_benchmark_stop=True), indent=2)+'\n')
    subprocess.run(argv, check=True)
    publish(OLD, 'RETARGETED', measured_run_unchanged=True, report_continuation=str(root),
        next='Implement/qualify same-tier sibling coalescence; benchmark E and mixed after v9 E')
    print(json.dumps(dict(report_continuation=str(root), unit=unit, measured_run_unchanged=True), indent=2))


def report_only(root):
    require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    publish(root, 'WAITING_FOR_E', measured=str(E), no_benchmark_stop=True)
    try:
        candidate.followup.wait_inactive(EUNIT, E/'tracked-service.status')
        candidate.completed(E, 'E', False)
        publish(root, 'REPORTING', measured=str(E)); candidate.report(E, 'E')
        publish(root, 'COMPLETE', measured=str(E), mixed_not_launched=True)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--retarget', action='store_true')
    choice.add_argument('--report-only', type=pathlib.Path)
    args = parser.parse_args()
    retarget() if args.retarget else report_only(args.report_only.resolve())
