#!/usr/bin/env python3
"""Read-only, exact-identity gate for the explicitly rejected candidate.

This is not a stop command, completion certificate, or permission to stop the
replacement. The historical FAILED/143 receipt is an intentional SIGTERM, not
an engine validation failure. The completed comparison anchor remains separate.
"""
import datetime
import json
import pathlib
import subprocess

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-merge-paced-run.20260928.kxmrea70')
STOPPED = CAMPAIGN/'growth.growth-kxmrea70/runs/axiom-on-growth-kxmrea70'
REQUEST_UTC = '2026-09-28T05:19:30Z'
IDENTITY = dict(unit='axiom-ycsb-eval-static-phases-growth-kxmrea70-axiom-on.service',
    service_pid='1301544', service_start_ticks='97927644',
    ycsb_pid='1301691', ycsb_start_ticks='97934614', wrapper_pid='1301688')
COORDINATOR = 'axiom-ycsb-merge-paced-kxmrea70.service'


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def check_receipts(status, request, coordinator):
    for key, value in IDENTITY.items():
        assert status[key] == value, (key, status.get(key), value)
    assert status['result_dir'] == str(STOPPED)
    assert status['state'] == 'FAILED' and status['exit'] == '143'
    assert status['permission_restore'] == 'PASS'
    expected = dict(stop_request_utc=REQUEST_UTC,
        reason='user_requested_rollback_to_checkpoint_and_reimplementation',
        status_path=str(STOPPED/'tracked-service.status'),
        expected_unit=IDENTITY['unit'], expected_main_pid=IDENTITY['service_pid'],
        expected_main_start_ticks=IDENTITY['service_start_ticks'],
        expected_native_pid=IDENTITY['ycsb_pid'],
        expected_native_start_ticks=IDENTITY['ycsb_start_ticks'],
        scope='only_this_candidate_not_any_replacement')
    assert request == expected
    when = lambda s: datetime.datetime.fromisoformat(s.replace('Z', '+00:00'))
    assert when(status['started_utc']) < when(REQUEST_UTC)
    assert when(status['permission_restore_utc']) >= when(REQUEST_UTC)
    assert coordinator['state'] == 'HALTED' and coordinator['automatic_retry'] is False


def check():
    status = fields(STOPPED/'tracked-service.status')
    check_receipts(status, fields(STOPPED/'stop-request.env'),
        json.loads((CAMPAIGN/'status.json').read_text()))
    for pid in ('1301525', IDENTITY['service_pid'], IDENTITY['ycsb_pid'], IDENTITY['wrapper_pid']):
        assert not pathlib.Path('/proc', pid).exists(), ('old PID still present', pid)
    for unit in (IDENTITY['unit'], COORDINATOR):
        for prop, expected in (('ActiveState', 'inactive'), ('MainPID', '0')):
            actual = subprocess.check_output(['systemctl', '--user', 'show', unit,
                '-p', prop, '--value'], text=True).strip()
            assert actual == expected, (unit, prop, actual)
    return dict(root=str(STOPPED), request_utc=REQUEST_UTC, identity=IDENTITY,
        terminal_kind='explicitly_stopped_not_completed', stop_request_exhausted=True)


if __name__ == '__main__':
    print(json.dumps(check(), indent=2))
