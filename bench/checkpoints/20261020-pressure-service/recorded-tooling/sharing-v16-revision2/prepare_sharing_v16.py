#!/usr/bin/env python3
"""Copy qualified launch/check scripts, adding only the authorized sharing flag."""
import ast
import datetime
import hashlib
import json
import re
from pathlib import Path
import subprocess

R = Path(__file__).resolve().parent
assert not (R / 'sharing-v16-plan.json').exists()
(R / 'sharing-v16').mkdir(exist_ok=False)
written = []


def replace(text, before, after):
    assert text.count(before) == 1, (before, text.count(before))
    return text.replace(before, after)


def write(name, text):
    p = R / name
    assert not p.exists(), p
    if name.endswith('.py'):
        ast.parse(text, filename=name)
    p.write_text(text)
    if name.endswith('.sh'):
        subprocess.run(['bash', '-n', str(p)], check=True)
    written.append(name)


gdb = (R / 'preflight-constructor.gdb').read_text()
gdb = replace(gdb, '    print("CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION")', '''    if gdb.selected_frame().architecture().name() != 'i386:x86-64':
        raise RuntimeError('configuration argument check requires the qualified x86-64 ABI')
    config = gdb.parse_and_eval('(axiom::DatabaseConfig*)$rsi').dereference()
    if not bool(config['page_cache_share_pipeline']):
        raise RuntimeError('cache sharing is not enabled')
    if int(config['page_cache_bytes']) != 65536 or int(config['memtable_pipeline_budget_bytes']) != 637534208:
        raise RuntimeError('cache or pipeline capacity changed')
    print('CONFIG_PREFLIGHT_SHARING_ENABLED floor_bytes=65536 pipeline_bytes=637534208')
    print("CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION")''')
write('preflight-sharing-constructor-v16.gdb', gdb)

for letter in 'abcdef':
    arm = letter.upper()
    count = 30000000 if letter == 'e' else 1000000000
    def rename(text):
        return re.sub(rf"(?<![A-Za-z0-9]){letter}-v16", f"sharing-{letter}-v16", text).replace(f"_{letter}_v16", f"_sharing_{letter}_v16")
    shell = rename((R / f'kv/run-{letter}-v16.sh').read_text())
    shell = replace(shell, '-p axiom.page_cache_bytes=65536 -s -load -run)',
                    '-p axiom.page_cache_bytes=65536 -p axiom.page_cache_share_pipeline=true -s -load -run)')
    write(f'kv/run-sharing-{letter}-v16.sh', shell)
    write(f'kv_preflight_sharing_{letter}_v16.py', f'''#!/usr/bin/env python3
from pathlib import Path
import json
import re
import sys
import sharing_v16_common as common
def check(binary, packet, properties=common.R / 'kv/storage_pool_ycsb.properties'):
    return common.preflight('{letter}', binary, packet, properties)
if __name__ == '__main__':
    print(json.dumps(check(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()), indent=2))
''')
    guard = rename((R / f'kv_candidate_guard_{letter}_v16.py').read_text())
    first, last = guard.index('elif action == "backup":'), guard.index('elif action == "invocation":')
    guard = guard[:first] + f'''elif action == "backup":
    assert os.geteuid() == 0
    whole = load('whole_pool_image')
    whole.preflight()
    image = ROOT / 'whole-pool-before-kv'
    receipt = json.loads((image / 'verified.json').read_text())
    assert receipt['state'] == 'VERIFIED'
    assert hashlib.sha256((image / 'index.json').read_bytes()).hexdigest() == receipt['index_sha256']
    index = whole.verify(image)
    # Recheck the predecessor's inactive identity through the owning user's bus.
    import sharing_v16_common as common
    verified = common.check_predecessor('{letter}', check_catalog=True)
    print(json.dumps(dict(state='BACKUP_AND_PREDECESSOR_VERIFIED', original_backup_units=len(index['units']), predecessor=verified)))
''' + guard[last:]
    write(f'kv_candidate_guard_sharing_{letter}_v16.py', guard)
    complete = rename((R / f'complete_kv_{letter}_v16.py').read_text())
    complete = replace(complete, f'    metrics.update(workload="{arm}"',
                       f"    import sharing_v16_common\n    metrics['sharing_validation'] = sharing_v16_common.validate_runtime('{letter}', packet, metrics)\n    metrics.update(workload=\"{arm}\"")
    # Both constructor check scripts are part of the reproducible archive.
    complete = replace(complete, '"preflight-constructor.gdb", "whole_pool_image.py",',
                       '"preflight-constructor.gdb", "preflight-sharing-constructor-v16.gdb", "whole_pool_image.py",')
    note_start = complete.index('finished_utc=utc(), note=')
    note_end = complete.index('\n', note_start)
    complete = complete[:note_start] + f'finished_utc=utc(), note="Sharing-only rerun of frozen v16, normal {arm} completion and reopen PASS; same scale and settings as retained {arm} except cache sharing enabled.")' + complete[note_end:]
    write(f'complete_kv_sharing_{letter}_v16.py', complete)
    reopen = rename((R / f'reopen_kv_{letter}_v16.py').read_text())
    reopen = reopen.replace('preflight-constructor.gdb', 'preflight-sharing-constructor-v16.gdb')
    write(f'reopen_kv_sharing_{letter}_v16.py', reopen)
    for kind in ('preserve_completed', 'monitor'):
        write(f'{kind}_kv_sharing_{letter}_v16.py', rename((R / f'{kind}_kv_{letter}_v16.py').read_text()))
    write(f'launch_sharing_{letter}_v16.py', f'''#!/usr/bin/env python3
import datetime, hashlib, json, os, subprocess
from pathlib import Path
import sharing_v16_common as common
R = Path(__file__).resolve().parent
common.check_predecessor('{letter}')
assert not (R / 'preparation-sharing-{letter}-v16.json').exists()
argv = ['bash', str(R / 'kv/run-sharing-{letter}-v16.sh'), '--launch', 'sharing-{letter}-v16', str(R / 'ycsb-v16/ycsb'), '1000000000', '{count}']
with (R / 'sharing-v16/launch-{letter}.log').open('w') as log:
    subprocess.run(argv, env=dict(os.environ, SCHED_MODE='pressure', FLUSH_EXEMPT='1'), stdout=log, stderr=subprocess.STDOUT, check=True)
launch = dict(line.split('=', 1) for line in (R / 'sharing-v16/launch-{letter}.log').read_text().splitlines() if '=' in line)
plan = common.check_plan()
tools = dict(plan['tools'])
tools['sharing-v16-plan.json'] = common.digest(R / 'sharing-v16-plan.json')
prep = dict(state='KV_LAUNCHED', workload='{arm}', records=1000000000, operations={count}, kv=launch, argv=argv,
            commit='01f027855c62eb353b8bcb34a02b6a31d13a99e4', uncommitted_candidate=True,
            created_utc=common.utc(), stop_authorization=None,
            configuration='Same frozen v16 binary and per-workload configuration, with cache sharing enabled by explicit user request.',
            source_manifest_sha256=common.digest(R / 'source-v16-manifest.json'), tool_hashes=tools,
            control='kv-{letter}-v16-summary.json', authorized_configuration_changes=plan['configuration_changes'])
(R / 'preparation-sharing-{letter}-v16.json').write_text(json.dumps(prep, indent=2) + '\\n')
print(json.dumps(prep), flush=True)
subprocess.run(['python3', '-B', str(R / 'complete_kv_sharing_{letter}_v16.py')], check=True)
''')

watch = (R / 'watch_bcdf_resources_v16.py').read_text().replace('bcdf-v16-status.json', 'sharing-v16-status.json').replace('BCDF_COMPLETE_AWAITING_JOINT_REVIEW', 'SHARING_COMPLETE_AWAITING_REVIEW')
watch = watch.replace('("b", "c", "d", "f")', 'tuple("abcdef")').replace('version = letter + "-v16"', 'version = "sharing-" + letter + "-v16"').replace('monitor_kv_{letter}_v16.py', 'monitor_kv_sharing_{letter}_v16.py').replace('measure_kv_bcdf_v16.py', 'measure_kv_sharing_v16.py')
write('watch_sharing_resources_v16.py', watch)
measure = (R / 'measure_kv_bcdf_v16.py').read_text().replace('("b-v16", "c-v16", "d-v16", "f-v16")', 'tuple("sharing-" + letter + "-v16" for letter in "abcdef")')
write('measure_kv_sharing_v16.py', measure)
status = (R / 'bcdf_status_v16.py').read_text().replace('bcdf-v16-status.json', 'sharing-v16-status.json').replace('"B"', '"A"').replace('preparation-{letter}-v16.json', 'preparation-sharing-{letter}-v16.json').replace('monitor_kv_{letter}_v16.py', 'monitor_kv_sharing_{letter}_v16.py').replace('completion-kv-{letter}-v16.json', 'completion-kv-sharing-{letter}-v16.json')
write('sharing_status_v16.py', status)
written += ['sharing_v16_common.py', 'prepare_sharing_v16.py', 'run_sharing_v16.py']
plan = dict(state='PREPARED_NOT_LAUNCHED', created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
            authorization='User: turn sharing on and rerun ycsb', order=list('abcdef'), records=1000000000,
            operations={letter: 30000000 if letter == 'e' else 1000000000 for letter in 'abcdef'},
            configuration_changes={'axiom.page_cache_share_pipeline': [False, True]}, engine_changes=False,
            binary_sha256=hashlib.sha256((R / 'ycsb-v16/ycsb').read_bytes()).hexdigest(),
            source_manifest_sha256=hashlib.sha256((R / 'source-v16-manifest.json').read_bytes()).hexdigest(),
            tools={name: hashlib.sha256((R / name).read_bytes()).hexdigest() for name in written},
            control_summaries={f'kv-{letter}-v16-summary.json': hashlib.sha256((R / f'kv-{letter}-v16-summary.json').read_bytes()).hexdigest() for letter in 'abcdef'},
            predecessor='Completed and archived F without sharing; user-authorized rerun reuses benchmark scratch.',
            stop_authorization=None)
(R / 'sharing-v16-plan.json').write_text(json.dumps(plan, indent=2) + '\n')
print(json.dumps(dict(state=plan['state'], tools=len(written), order=plan['order'], binary_sha256=plan['binary_sha256'])))
