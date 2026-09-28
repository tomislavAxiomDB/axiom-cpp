#!/usr/bin/env python3
"""Read-only matched elapsed-time progress; F READ calls equal logical tx."""
import json
import pathlib
import re
import subprocess

ROOT = pathlib.Path('/home/ubuntu/axiom-f-sharing.20260925.a0yqq3lt/runs')
p = json.loads(subprocess.check_output(['python3', '-B', str(ROOT / 'F-on/progress.py')], text=True))
progress = p.get('progress', {})
result = dict(state=p.get('state'), on=progress, resources=p.get('resources_recent'))
if progress.get('kind') == 'WORKLOAD' and progress.get('seconds', 0) > 0:
    wanted = progress['seconds']
    with (ROOT / 'F-off/run.log').open() as f:
        for line in f:
            m = re.search(r' (\d+) sec: .*?\[READ: Count=(\d+)', line)
            if m and int(m[1]) == wanted:
                off = int(m[2])
                result['off_same_elapsed'] = dict(seconds=wanted, transactions=off, tx_s=off / wanted)
                result['on_delta_percent_same_elapsed'] = 100 * (progress['operations'] / off - 1)
                break
print(json.dumps(result, indent=2))
