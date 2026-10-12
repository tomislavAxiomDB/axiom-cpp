#!/usr/bin/env python3
"""Verify the exact stopped prototype; never authorize stopping its replacement."""
import datetime
import json
import pathlib
import subprocess

CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-semantics-visibility-run.20261005.g4ogsit5')
STOPPED = CAMPAIGN/'growth.growth-g4ogsit5/runs/axiom-on-growth-g4ogsit5'
REQUEST = CAMPAIGN/'stop-request.20261005T210238Z.json'
REQUEST_UTC = '2026-10-05T21:02:38Z'
IDENTITY = dict(unit='axiom-ycsb-eval-static-phases-growth-g4ogsit5-axiom-on.service',
    service_pid='2161749', service_start_ticks='164256248',
    ycsb_pid='2161911', ycsb_start_ticks='164263225', wrapper_pid='2161908')
COORDINATOR = 'axiom-ycsb-semantics-visibility-g4ogsit5.service'


def fields(text):
    return dict(line.split('=', 1) for line in text.splitlines() if '=' in line)


def check_receipts(status, request, coordinator):
    for key, value in IDENTITY.items():
        assert status[key] == value, (key, status.get(key), value)
    assert status['result_dir'] == str(STOPPED)
    assert status['state'] == 'FAILED' and status['exit'] == '143'
    assert status['permission_restore'] == 'PASS'
    assert request['request_utc'] == REQUEST_UTC
    assert request['request'] == 'Stop the identified prototype and redo it without the global completion barrier.'
    assert request['status_file'] == str(STOPPED/'tracked-service.status')
    assert request['expected_unit'] == IDENTITY['unit']
    assert str(request['expected_main_pid']) == IDENTITY['service_pid']
    assert str(request['expected_native_pid']) == IDENTITY['ycsb_pid']
    original = fields(request['status_at_request'])
    assert original['state'] == 'RUNNING'
    assert all(original[key] == value for key, value in IDENTITY.items())
    assert original['started_utc'] == status['started_utc']
    when = lambda s: datetime.datetime.fromisoformat(s.replace('Z', '+00:00'))
    assert when(status['started_utc']) < when(REQUEST_UTC)
    assert when(status['permission_restore_utc']) >= when(REQUEST_UTC)
    assert coordinator['state'] == 'HALTED' and coordinator['automatic_retry'] is False


def check():
    status = fields((STOPPED/'tracked-service.status').read_text())
    check_receipts(status, json.loads(REQUEST.read_text()),
                   json.loads((CAMPAIGN/'status.json').read_text()))
    for pid in ('2161732', IDENTITY['service_pid'], IDENTITY['ycsb_pid'], IDENTITY['wrapper_pid']):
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
