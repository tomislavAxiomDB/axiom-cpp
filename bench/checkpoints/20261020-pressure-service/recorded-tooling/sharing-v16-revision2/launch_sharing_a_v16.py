#!/usr/bin/env python3
import datetime, hashlib, json, os, subprocess
from pathlib import Path
import sharing_v16_common as common
R = Path(__file__).resolve().parent
common.check_predecessor('a')
assert not (R / 'preparation-sharing-a-v16.json').exists()
argv = ['bash', str(R / 'kv/run-sharing-a-v16.sh'), '--launch', 'sharing-a-v16', str(R / 'ycsb-v16/ycsb'), '1000000000', '1000000000']
with (R / 'sharing-v16/launch-a.log').open('w') as log:
    subprocess.run(argv, env=dict(os.environ, SCHED_MODE='pressure', FLUSH_EXEMPT='1'), stdout=log, stderr=subprocess.STDOUT, check=True)
launch = dict(line.split('=', 1) for line in (R / 'sharing-v16/launch-a.log').read_text().splitlines() if '=' in line)
plan = common.check_plan()
tools = dict(plan['tools'])
tools['sharing-v16-plan.json'] = common.digest(R / 'sharing-v16-plan.json')
prep = dict(state='KV_LAUNCHED', workload='A', records=1000000000, operations=1000000000, kv=launch, argv=argv,
            commit='01f027855c62eb353b8bcb34a02b6a31d13a99e4', uncommitted_candidate=True,
            created_utc=common.utc(), stop_authorization=None,
            configuration='Same frozen v16 binary and per-workload configuration, with cache sharing enabled by explicit user request.',
            source_manifest_sha256=common.digest(R / 'source-v16-manifest.json'), tool_hashes=tools,
            control='kv-a-v16-summary.json', authorized_configuration_changes=plan['configuration_changes'])
(R / 'preparation-sharing-a-v16.json').write_text(json.dumps(prep, indent=2) + '\n')
print(json.dumps(prep), flush=True)
subprocess.run(['python3', '-B', str(R / 'complete_kv_sharing_a_v16.py')], check=True)
