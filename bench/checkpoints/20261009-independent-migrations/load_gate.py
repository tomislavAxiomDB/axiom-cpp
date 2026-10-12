#!/usr/bin/env python3
"""Observe this candidate's completed load; reject only its exact tracked run."""

from pathlib import Path
import datetime
import hashlib
import json
import math
import subprocess
import sys
import time


BASELINE = Path('/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114/axiom.jsonl')
BASELINE_SHA256 = '88eed26d1cc5c98d31fe5ff027085b850f7a06a8cec72880ab994a1af3052bf4'
STOP_GUARD = Path('/mnt/nvme1/axiom-independent-migrations.20261009/bench/stop_tracked_ycsb_run.sh')
PACKET_PREFIX = 'axiom-relational-independent-migrations.'
UNIT_PREFIX = 'axiom-ycsb-eval-relational-independent-migrations-'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def save(path, value):
    temporary = path.with_suffix(path.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def rows_so_far(path):
    try:
        lines = path.read_text().splitlines()
    except FileNotFoundError:
        return []
    rows = []
    for index, line in enumerate(lines):
        try:
            rows.append(json.loads(line))
        except json.JSONDecodeError:
            require(index == len(lines) - 1, 'invalid native JSON before the final partial line')
    return rows


def tracked_identity(path, root, unit, main_pid):
    fields = {}
    for line in path.read_text().splitlines():
        key, value = line.split('=', 1)
        require(key not in fields, 'duplicate tracked-service field: ' + key)
        fields[key] = value
    require(fields.get('unit') == unit, 'tracked unit identity changed')
    require(fields.get('service_pid') == str(main_pid), 'tracked main PID identity changed')
    require(fields.get('service_scope') == 'user', 'unexpected tracked service scope')
    require(fields.get('result_dir') == str(root), 'tracked packet identity changed')
    started = fields.get('started_utc', '')
    datetime.datetime.strptime(started, '%Y-%m-%dT%H:%M:%SZ')
    return fields


def main():
    require(len(sys.argv) == 2, 'usage: load_gate.py PACKET')
    root = Path(sys.argv[1]).resolve()
    require(root.parent == Path('/mnt/nvme1') and root.name.startswith(PACKET_PREFIX),
            'unexpected independent-migrations packet')
    baseline_bytes = BASELINE.read_bytes()
    require(hashlib.sha256(baseline_bytes).hexdigest() == BASELINE_SHA256,
            'committed snapshot load evidence changed')
    baseline_rows = [json.loads(line) for line in baseline_bytes.decode().splitlines()]
    loads = [row for row in baseline_rows
             if row.get('event') == 'phase' and row.get('phase') == 'load']
    require(len(loads) == 1, 'committed snapshot has no unique completed load')
    load = loads[0]
    expected = json.loads((root / 'axiom-expected-config.json').read_text())
    launch = json.loads((root / 'launch-command.json').read_text())
    units = [arg.split('=', 1)[1] for arg in launch if arg.startswith('--unit=')]
    require(len(units) == 1, 'launch has no unique tracked unit')
    unit = units[0]
    require(unit.startswith(UNIT_PREFIX) and unit.endswith('.service'), 'unexpected candidate unit')
    require(STOP_GUARD.is_file(), 'candidate worktree stop guard missing')
    output = root / 'load-acceptance-gate.json'
    require(not output.exists(), 'load gate already attempted; preserve its receipt')
    status_path = root / 'tracked-service.status'
    state = dict(state='WAITING_FOR_LOAD', parent='ACTIVE', started_utc=utc(),
                 packet=str(root), unit=unit, status_path=str(status_path),
                 criterion='completed fresh load calls_s >= retained committed snapshot load calls_s',
                 baseline=str(BASELINE), baseline_sha256=BASELINE_SHA256,
                 baseline_calls_s=load['calls_s'], baseline_records=load['records'],
                 baseline_callers=load['callers'],
                 scope='Candidate acceptance only; unchanged engine configuration and workload duration.')
    save(output, state)
    try:
        main_pid = None
        while True:
            comparison = json.loads((root / 'comparison.json').read_text())
            require(comparison['unit'] == unit and
                    comparison['execution_mode'] == 'retained-control' and
                    comparison['executed_engines'] == ['axiom'],
                    'candidate execution identity or retained-control mode changed')
            if main_pid is None:
                main_pid = comparison['service_pid']
                require(isinstance(main_pid, int) and not isinstance(main_pid, bool) and main_pid > 0,
                        'invalid tracked main PID')
                identity = tracked_identity(status_path, root, unit, main_pid)
                require(identity['started_utc'] == comparison['started_utc'],
                        'tracked launch timestamp differs from comparison')
                state.update(service_pid=main_pid, tracked_started_utc=identity['started_utc'])
                save(output, state)
            require(comparison['service_pid'] == main_pid, 'candidate main PID changed')
            identity = tracked_identity(status_path, root, unit, main_pid)
            require(identity['started_utc'] == state['tracked_started_utc'],
                    'candidate launch timestamp changed')
            rows = rows_so_far(root / 'axiom.jsonl')
            if rows:
                require(rows[0]['event'] == 'config' and
                        rows[0]['engine_config'] == expected['engine_config'],
                        'native effective configuration changed')
            candidate_loads = [row for row in rows
                               if row.get('event') == 'phase' and row.get('phase') == 'load']
            require(len(candidate_loads) <= 1, 'duplicate candidate completed load')
            if candidate_loads:
                candidate = candidate_loads[0]
                require(candidate['records'] == load['records'] == candidate['calls'] and
                        candidate['callers'] == load['callers'], 'fresh load dimensions changed')
                rate = candidate['calls_s']
                require(isinstance(rate, (int, float)) and not isinstance(rate, bool) and
                        math.isfinite(rate) and rate > 0, 'invalid completed load rate')
                state.update(observed_utc=utc(), candidate_load=candidate,
                             rate_ratio=rate / load['calls_s'])
                if rate >= load['calls_s']:
                    state.update(state='PASS_LOAD_GATE',
                                 decision='Continue the unchanged full mixed evaluation; load alone does not accept this candidate.')
                    save(output, state)
                    break
                require(comparison['state'] == 'RUNNING' and identity['state'] == 'RUNNING',
                        'rejected candidate is no longer the running tracked launch')
                requested = utc()
                request = dict(requested_utc=requested, requested_by='agent', unit=unit,
                               main_pid=main_pid, status_path=str(status_path),
                               started_utc=state['tracked_started_utc'],
                               reason='Predeclared candidate load-acceptance gate failed; parent objective continues.',
                               source='authorized staged evaluation')
                stop = root / 'stop-request.json'
                with stop.open('x') as receipt:
                    receipt.write(json.dumps(request, indent=2) + '\n')
                state.update(state='REJECTED_LOAD_STOP_REQUESTED', stop_request=request)
                save(output, state)
                command = [str(STOP_GUARD), str(status_path), unit, str(main_pid), requested]
                with (root / 'load-gate-stop.log').open('x') as log:
                    subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
                state.update(state='REJECTED_LOAD_STOPPED',
                             decision='Preserve incomplete native evidence and continue the parent investigation.')
                save(output, state)
                break
            require(comparison['state'] == 'RUNNING', 'candidate ended without a completed load')
            time.sleep(1)
    except BaseException as error:
        state.update(state='GATE_OBSERVER_FAILED', failure=str(error), finished_utc=utc())
        save(output, state)
        raise
    state['finished_utc'] = utc()
    save(output, state)
    print(json.dumps(dict(state=state['state'], packet=str(root), rate_ratio=state['rate_ratio'])), flush=True)


if __name__ == '__main__':
    main()
