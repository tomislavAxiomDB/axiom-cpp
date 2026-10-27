#!/usr/bin/env python3
import datetime, hashlib, json, os, subprocess
from pathlib import Path
import waloff_v17_common as common
R = Path(__file__).resolve().parent
common.check_predecessor('f')
assert not (R / 'preparation-waloff-f-v17.json').exists()
argv = ['bash', str(R / 'kv/run-waloff-f-v17.sh'), '--launch', 'waloff-f-v17', str(R / 'ycsb-v17/ycsb'), '1000000000', '1000000000']
with (R / 'waloff-v17/launch-f.log').open('w') as log:
    subprocess.run(argv, env=dict(os.environ, SCHED_MODE='pressure', FLUSH_EXEMPT='1'), stdout=log, stderr=subprocess.STDOUT, check=True)
launch = dict(line.split('=', 1) for line in (R / 'waloff-v17/launch-f.log').read_text().splitlines() if '=' in line)
plan = common.check_plan()
tools = dict(plan['tools'])
tools['waloff-v17-plan.json'] = common.digest(R / 'waloff-v17-plan.json')
prep = dict(state='KV_LAUNCHED', workload='F', records=1000000000, operations=1000000000, kv=launch, argv=argv,
            commit='01f027855c62eb353b8bcb34a02b6a31d13a99e4', uncommitted_candidate=True,
            created_utc=common.utc(), stop_authorization=None,
            configuration='WAL disabled as requested; sharing and all workload settings retained. v17 differs from v16 by the validated compaction journal ownership correction required after D reopen deadlocked.',
            source_manifest_sha256=common.digest(R / 'source-v17-manifest.json'), tool_hashes=tools,
            control='kv-sharing-f-v16-summary.json', authorized_configuration_changes=plan['configuration_changes'])
(R / 'preparation-waloff-f-v17.json').write_text(json.dumps(prep, indent=2) + '\n')
print(json.dumps(prep), flush=True)
subprocess.run(['python3', '-B', str(R / 'complete_kv_waloff_f_v17.py')], check=True)
