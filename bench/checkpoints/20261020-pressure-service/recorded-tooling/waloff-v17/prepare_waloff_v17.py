#!/usr/bin/env python3
"""Resume only E and F after fixing and validating D's original compaction deadlock."""
import ast, datetime, hashlib, json, pathlib, re, shutil, subprocess
R=pathlib.Path(__file__).resolve().parent
assert not (R/'waloff-v17-plan.json').exists()
(R/'waloff-v17').mkdir(exist_ok=False)
written=[]
def digest(p):
    with pathlib.Path(p).open('rb') as f: return hashlib.file_digest(f,'sha256').hexdigest()
def transform(s):
    s=s.replace('v16','v17')
    # Retained controls are the already completed WAL-on v16 runs.
    s=re.sub(r'(sharing-[^\s\'\"]*?)v17',r'\1v16',s)
    return s
def once(s,a,b):
    assert s.count(a)==1,(a,s.count(a))
    return s.replace(a,b)
def write(name,s):
    p=R/name; assert not p.exists(),name
    if name.endswith('.py'): ast.parse(s,filename=name)
    p.write_text(s)
    if name.endswith('.sh'): subprocess.run(['bash','-n',str(p)],check=True)
    written.append(name)
s=transform((R/'waloff_v16_common.py').read_text())
s=once(s,"ORDER = list('abdef')","ORDER = list('ef')")
a=s.index("    predecessor = 'sharing-f-v16'")
b=s.index('    packet = Path(summary[\'packet\'])',a)
s=s[:a]+'''    if letter == 'e':
        predecessor = 'waloff-d-v16'
        previous_letter = 'd'
        assert read('waloff-v16-status.json')['state'] == 'FAILED'
        assert read('completion-kv-waloff-d-v16.json')['state'] == 'FAILED'
        assert read('kv-waloff-d-v16-reopen/status.json')['state'] == 'FAILED'
        assert read('kv-waloff-d-v17-recovery/status.json')['state'] == 'PASS'
        archive = read('waloff-d-v17-recovery-archive.json')
        assert archive['original_reopen'] == 'FAILED' and archive['corrected_recovery'] == 'PASS'
        preserved = read('kv-waloff-d-v17-recovered-pool-evidence/receipt.json')
    else:
        predecessor = 'waloff-e-v17'
        previous_letter = 'e'
        assert read(f'completion-kv-{predecessor}.json')['state'] == 'E_VALIDATED_AND_ARCHIVED'
        assert read(f'kv-{predecessor}-reopen/status.json')['state'] == 'PASS'
        archive = read(f'kv-{predecessor}-archive.json')
        preserved = read(f'kv-{predecessor}-pool-evidence/receipt.json')
    summary = read(f'kv-{predecessor}-summary.json')
    assert summary['exit_status'] == 0 and not summary['errors']
    assert summary['phases']['load']['operations'] == 1000000000
    assert summary['phases']['run']['operations'] == operations(previous_letter)
    assert archive['state'] == 'VERIFIED' and preserved['state'] == 'PRESERVED'
    assert digest(archive['archive']) == archive['sha256']
    assert archive['catalog_sha256'] == preserved['catalog_sha256']
'''+s[b:]
s=once(s,"    assert digest(binary) == old['binary_sha256']","    assert digest(binary) == read('waloff-v17-plan.json')['binary_sha256']")
s=once(s,"    plan = read('waloff-v17-plan.json')","""    plan = read('waloff-v17-plan.json')
    assert read('validation-v17.json')['state'] == 'PASS'
    for kind, expected in [('baseline-v2', 'REPRODUCED'), ('candidate-v2', 'PASS'), ('candidate-asan-v2', 'PASS')]:
        assert read('journal-handoff-regression/' + kind + '-status.json')['state'] == expected
    assert read('kv-waloff-d-v17-recovery/status.json')['state'] == 'PASS'""")
s=s.replace('Checks for the explicitly requested waloff-only rerun of frozen v17.','Checks for the remaining WAL-off E/F runs with the validated compaction ownership fix.')
write('waloff_v17_common.py',s)
write('preflight-waloff-constructor-v17.gdb',(R/'preflight-waloff-constructor-v16.gdb').read_text())
for letter in 'ef':
    names=[f'kv/run-waloff-{letter}-v16.sh']+[f'{kind}_waloff_{letter}_v16.py' for kind in ('kv_preflight','kv_candidate_guard','complete_kv','reopen_kv','preserve_completed_kv','monitor_kv','launch')]
    for oldname in names:
        s=transform((R/oldname).read_text())
        if oldname.startswith('monitor_'):
            marker='        identity = dict(native_pid=int(path.name),'
            addition='''        # The measured child is owned by /usr/bin/time. Constructor preflight
        # runs the same argv under gdb and must never become the sampled PID.
        proc_fields = (path / 'stat').read_text().rsplit(')', 1)[1].split()
        parent = pathlib.Path('/proc') / proc_fields[1]
        if (parent / 'comm').read_text().strip() != 'time':
            continue
        if status['unit'] not in (path / 'cgroup').read_text():
            continue
'''
            s=once(s,marker,addition+marker)
        if oldname.startswith('launch_'):
            s=s.replace('Same frozen v17 binary and sharing-on per-workload configuration, with WAL disabled by explicit user request.','WAL disabled as requested; sharing and all workload settings retained. v17 differs from v16 by the validated compaction journal ownership correction required after D reopen deadlocked.')
        if oldname.startswith('complete_'):
            s=s.replace('WAL-off rerun of frozen v17 with sharing retained,','WAL-off run of v17 with validated compaction ownership fix and sharing retained,')
            s=s.replace('except WAL disabled; sharing remains enabled.','except WAL disabled; compaction ownership fix also differs from retained v16 control. Sharing remains enabled.')
        write(oldname.replace('v16','v17'),s)
for name in ['run_waloff_v16.py','watch_waloff_resources_v16.py','measure_kv_waloff_v16.py','waloff_status_v16.py']:
    s=transform((R/name).read_text()).replace("'ABDEF'","'EF'").replace("'abdef'","'ef'").replace('"abdef"','"ef"').replace('"A"','"E"')
    s=s.replace('A-F waloff-only comparison','remaining E/F WAL-off runs after corrected D recovery')
    write(name.replace('v16','v17'),s)
written += ['prepare_waloff_v17.py','summarize_results.py','whole_pool_image.py','preflight-constructor.gdb','kv/storage_pool_ycsb.properties','source-v17.patch']
old=json.loads((R/'waloff-v16-plan.json').read_text())
plan=dict(state='PREPARED_NOT_LAUNCHED',created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    authorization=old['authorization'],order=list('ef'),records=old['records'],operations={l:old['operations'][l] for l in 'ef'},
    configuration_changes=old['configuration_changes'],sharing_enabled=True,
    engine_changes='v17 compaction ownership fallback fixes reproduced bounded-journal deadlock. Same memory limits and engine configuration.',
    comparison_caveat='A/B/D measured with v16; E/F use v17. Retained WAL-on controls use v16, so E/F differences cannot be attributed solely to the WAL toggle.',
    retained_readonly_workload=old['retained_readonly_workload'],
    binary_sha256=digest(R/'ycsb-v17/ycsb'),source_manifest_sha256=digest(R/'source-v17-manifest.json'),
    tools={n:digest(R/n) for n in written},control_summaries=old['control_summaries'],
    predecessor='Original D v16 failure preserved; same retained database recovered and normally closed with qualified v17; archive verified.',stop_authorization=None)
(R/'waloff-v17-plan.json').write_text(json.dumps(plan,indent=2)+'\n')
for dest in [pathlib.Path('/home/ubuntu/axiom-pressure-service-results.20261020')/'waloff-v17-tools',pathlib.Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service/recorded-tooling/waloff-v17')]:
    dest.mkdir(parents=True,exist_ok=True)
    for name in written+['waloff-v17-plan.json']:
        (dest/name).parent.mkdir(parents=True,exist_ok=True); shutil.copy2(R/name,dest/name)
print(json.dumps(dict(state=plan['state'],tools=len(written),order=plan['order'],binary_sha256=plan['binary_sha256'])))
