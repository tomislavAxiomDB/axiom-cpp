#!/usr/bin/env python3
"""Independent, identity-bound process-RSS/disk guard for a tuning service."""
import json
import pathlib
import re
import shutil
import subprocess
import sys
import time

from run_bftree import put_json, require, stamp, status, ticks

RSS_LIMIT = int(7.3 * 1024**3)
DISK_RESERVE = 64 * 1024**3
ROOT_RESERVE = 384 * 1024**2


def problem(values):
    if values.get('VmHWM', 0) > RSS_LIMIT:
        return 'native process RSS/HWM exceeds 7.3 GiB'
    if values.get('VmSwap', 0):
        return 'native process has swapped pages'
    if values['disk_free_bytes'] < DISK_RESERVE:
        return 'NVMe1 free space below 64 GiB reserve'
    if values['root_free_bytes'] < ROOT_RESERVE:
        return 'root free space below 384 MiB reserve'
    return None


def stop_request(root, spec, tracked, live, reason, values):
    require(tracked['unit'] == spec['unit'] and live['ActiveState'] == 'active' and
            live['MainPID'] == tracked['service_pid'] and
            ticks(int(tracked['service_pid'])) == tracked['service_start_ticks'],
            'stop target identity changed')
    return dict(requested_utc=stamp(), reason=reason, observations=values,
                status_file=str(root / 'tracked-service.status'), unit=spec['unit'],
                service_pid=int(tracked['service_pid']),
                service_start_ticks=tracked['service_start_ticks'],
                applies_only_to_started_utc=tracked['started_utc'])


def main(root):
    require(root == pathlib.Path(__file__).resolve().parent and
            root.parent == pathlib.Path('/home/ubuntu') and
            root.name.startswith(('axiom-bftree-tuning.', 'axiom-bftree-screen.')),
            'not a frozen tuning directory')
    subprocess.run(['sha256sum', '--check', '--quiet', 'input.sha256'], cwd=root, check=True)
    spec = json.loads((root / 'spec.json').read_text())
    require(spec['kind'] in ('screen', 'tuning') and spec['rss_limit_bytes'] == RSS_LIMIT,
            'unexpected tuning/RSS policy')
    started = time.monotonic()
    while True:
        result = subprocess.check_output(['systemctl', 'show', spec['unit'],
                    '-p', 'MainPID', '-p', 'ActiveState'], text=True)
        live = dict(line.split('=', 1) for line in result.splitlines())
        tracked_path = root / 'tracked-service.status'
        if live['MainPID'] == '0' and live['ActiveState'] in ('inactive', 'failed'):
            put_json(root / 'guard-result.json', dict(state='SERVICE_EXITED', finished_utc=stamp(),
                     unit=spec['unit'], service_state=live['ActiveState']))
            return
        if not tracked_path.exists():
            require(time.monotonic() - started < 30, 'native launch identity not published')
            time.sleep(.2)
            continue
        tracked = dict(line.split('=', 1) for line in tracked_path.read_text().splitlines())
        values = dict(disk_free_bytes=shutil.disk_usage('/mnt/nvme1').free,
                      root_free_bytes=shutil.disk_usage(root).free)
        pid = tracked.get('ycsb_pid')
        if pid:
            try:
                if ticks(int(pid)) == tracked.get('ycsb_start_ticks'):
                    values.update({key: int(value) * 1024 for key, value in re.findall(
                        r'^(VmHWM|VmRSS|VmSwap):\s+([0-9]+)',
                        pathlib.Path('/proc', pid, 'status').read_text(), re.M)})
            except (FileNotFoundError, ProcessLookupError):
                pass  # An ordinary exit will be recognized on the next iteration.
        reason = problem(values)
        trigger = root / 'guard-trigger.json'
        if trigger.exists():
            reason = 'native observer failure: ' + json.loads(trigger.read_text())['reason']
        if time.monotonic() - started > spec['timeout_seconds'] + 5:
            reason = 'bounded tuning deadline exceeded'
        if reason and live['ActiveState'] == 'active' and tracked.get('state') == 'RUNNING':
            request = stop_request(root, spec, tracked, live, reason, values)
            put_json(root / 'STOP-REQUEST.json', request)
            with (root / 'guard-stop.log').open('x') as output:
                subprocess.run(['bash', str(root / 'stop_tracked_ycsb_run.sh'), request['status_file'],
                    request['unit'], str(request['service_pid']), request['requested_utc']],
                    stdout=output, stderr=subprocess.STDOUT, check=True, timeout=45)
            put_json(root / 'STOPPED-RESULT.json', dict(request, finished_utc=stamp(),
                     validation='INCOMPLETE_NOT_A_SCORE', receipt_consumed=True))
            status(root, state='STOPPED', validation='INCOMPLETE_NOT_A_SCORE',
                   stop_request_utc=request['requested_utc'], finished_utc=stamp(),
                   stop_receipt_consumed='true')
            return
        time.sleep(1)


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]).resolve())
