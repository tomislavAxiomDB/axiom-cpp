#!/usr/bin/env python3
"""Replace only the agent-owned future-work coordinator; leave measured E alone.

The v8 runtime controller has a demonstrated cost-model error. Finish/report
its E evidence, but do not automatically spend a v8 mixed trial on that error.
This is a scheduling revision, NOT a user benchmark-stop request. No raw-device,
database, benchmark process, frozen input or result is modified.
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
E = pathlib.Path('/home/ubuntu/axiom-pressure-e-5b.20260924.ia_r_r2l')
OLD = pathlib.Path('/home/ubuntu/axiom-pressure-followup.20260924.o7c8mppm')
UNIT = 'axiom-ycsb-eval-static-pressure-followup-o7c8mppm.service'
EUNIT = 'axiom-ycsb-eval-static-pressure-e-5b-ia-r-r2l.service'
sys.path.insert(0, str(HERE)); sys.path.insert(0, str(E))
import pressure_endpoint as candidate
from shared_followup import publish
require, support = candidate.require, candidate.support


def ticks(pid):
    return pathlib.Path('/proc', str(pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]


def measured_identity():
    require(support.live(EUNIT) == dict(MainPID='2885203', ActiveState='active'), 'E service changed')
    status = support.fields(E/'tracked-service.status')
    for key, value in dict(unit=EUNIT, service_pid='2885203', service_start_ticks='68623205',
        ycsb_pid='2885566', ycsb_start_ticks='68629690', started_utc='2026-09-24T18:50:30Z').items():
        require(status.get(key) == value, 'E identity changed: '+key)
    require(ticks(2885203) == '68623205' and ticks(2885566) == '68629690', 'E PID reuse')
    for pid in (2885203, 2885566):
        require(EUNIT in pathlib.Path('/proc', str(pid), 'cgroup').read_text(), 'E ownership changed')
    return status


def retarget():
    before = measured_identity()
    require(support.live(UNIT) == dict(MainPID='2883477', ActiveState='active') and
        ticks(2883477) == '68605137', 'coordinator identity changed')
    cg = pathlib.Path('/proc/2883477/cgroup').read_text()
    require(UNIT in cg and EUNIT not in cg, 'coordinator shares benchmark ownership')
    cmd = pathlib.Path('/proc/2883477/cmdline').read_bytes().split(b'\0')
    require(cmd[:6] == [b'/usr/bin/python3', b'-B',
        b'/home/ubuntu/axiom-pressure-e-qualify.20260924.sanro1fw/pressure_endpoint.py',
        b'--continue', str(OLD).encode(), b'/home/ubuntu/axiom-pressure-e-qualify.20260924.sanro1fw'],
        'not the exact future-work coordinator')
    previous = json.loads((OLD/'status.json').read_text())
    require(previous['state'] == 'FULL_RUNNING' and previous['successor']['root'] == str(E),
        'coordinator advanced; no termination authorized by this script')
    receipt = OLD/'retargeting.json'
    require(not receipt.exists(), 'retarget already recorded')
    value = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        reason='Separate admission rewrite-cost estimate from runtime foreground I/O pressure',
        scope='agent-owned future-work coordinator only; no benchmark stop',
        coordinator_pid=2883477, coordinator_start_ticks='68605137',
        previous=previous, measured_before=before)
    with receipt.open('x') as out: json.dump(value, out, indent=2)
    # A pidfd binds this signal to this exact process, not a reusable PID.
    fd = os.pidfd_open(2883477)
    try:
        require(ticks(2883477) == '68605137', 'coordinator PID changed before signal')
        signal.pidfd_send_signal(fd, signal.SIGTERM)
    finally: os.close(fd)
    deadline = time.monotonic()+15
    while support.live(UNIT)['ActiveState'] in ('active', 'activating', 'deactivating'):
        require(time.monotonic() < deadline, 'coordinator exit not confirmed')
        time.sleep(.1)
    measured_identity()
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-pressure-report.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-pressure-report-'+root.name.rsplit('.',1)[1].replace('_','-')+'.service'
    argv = ['systemd-run','--user','--quiet','--collect','--unit='+unit,
        '--property=Type=exec','--property=KillMode=control-group', sys.executable, '-B',
        str(HERE/'retarget_pressure_followup.py'), '--report-only', str(root)]
    (root/'launch.json').write_text(json.dumps(dict(unit=unit, root=str(root), measured=str(E),
        argv=argv, no_benchmark_stop=True), indent=2)+'\n')
    subprocess.run(argv, check=True)
    publish(OLD, 'RETARGETED', measured_run_unchanged=True, report_continuation=str(root),
        next='Qualify corrected runtime controller after v8 E completes; then run E and mixed')
    print(json.dumps(dict(report_continuation=str(root), unit=unit, measured_run_unchanged=True), indent=2))


def report_only(root):
    require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    publish(root, 'WAITING_FOR_E', measured=str(E), no_benchmark_stop=True)
    candidate.followup.wait_inactive(EUNIT, E/'tracked-service.status')
    candidate.completed(E, 'E', False)
    publish(root, 'REPORTING', measured=str(E)); candidate.report(E, 'E')
    publish(root, 'COMPLETE', measured=str(E), mixed_not_launched=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--retarget', action='store_true')
    choice.add_argument('--report-only', type=pathlib.Path)
    args = parser.parse_args()
    retarget() if args.retarget else report_only(args.report_only.resolve())
