#!/usr/bin/env python3
"""Prepare the authorized WAL-off A/B/D/E/F runs; retain sharing and all controls."""
import ast
import datetime
import hashlib
import json
from pathlib import Path
import subprocess

R = Path(__file__).resolve().parent
ORDER = 'abdef'
assert not (R / 'waloff-v16-plan.json').exists()
(R / 'waloff-v16').mkdir(exist_ok=False)
written = []


def once(text, before, after):
    assert text.count(before) == 1, (before, text.count(before))
    return text.replace(before, after)


def names(text):
    # These complete namespace tokens cannot match ycsb-v16, source-v16,
    # benchmark-build-v16, or the page_cache_share_pipeline property.
    return (text.replace('sharing-', 'waloff-')
                .replace('sharing_v16', 'waloff_v16')
                .replace('_sharing_', '_waloff_')
                .replace('sharing_status_v16', 'waloff_status_v16'))


def write(name, text):
    p = R / name
    assert not p.exists(), p
    if name.endswith('.py'):
        ast.parse(text, filename=name)
    p.write_text(text)
    if name.endswith('.sh'):
        subprocess.run(['bash', '-n', str(p)], check=True)
    written.append(name)


common = names((R / 'sharing_v16_common.py').read_text())
common = once(common, "ORDER = list('abcdef')", "ORDER = list('abdef')")
common = once(common, "predecessor = 'f-v16'", "predecessor = 'sharing-f-v16'")
common = once(common, "read(f'preparation-{letter}-v16.json')", "read(f'preparation-sharing-{letter}-v16.json')")
common = once(common,
    "    assert not any(a.startswith('axiom.page_cache_share_pipeline=') for a in argv)",
    "    assert argv.count('axiom.page_cache_share_pipeline=true') == 1\n"
    "    assert not any(a.startswith('axiom.disable_wal=') for a in argv)")
common = once(common, "i = argv.index('axiom.page_cache_bytes=65536') + 1",
              "i = argv.index('axiom.page_cache_share_pipeline=true') + 1")
common = once(common, "argv[i:i] = ['-p', 'axiom.page_cache_share_pipeline=true']",
              "argv[i:i] = ['-p', 'axiom.disable_wal=true']")
common = once(common,
    "    assert observed == [old['effective_configuration']], (observed, old['effective_configuration'])",
    "    expected = waloff_config(old['effective_configuration'])\n"
    "    assert 'CONFIG_PREFLIGHT_WAL_DISABLED' in text\n"
    "    assert observed == [expected], (observed, expected)")
common = once(common,
    "authorized_configuration_changes={'axiom.page_cache_share_pipeline': [False, True]}",
    "wal_disabled=True, authorized_configuration_changes={'axiom.disable_wal': [False, True]}")
common = once(common,
    "    assert metrics['effective_configuration'] == read(f'kv-{letter}-v16-summary.json')['effective_configuration']",
    "    assert metrics['effective_configuration'] == waloff_config(read(f'kv-sharing-{letter}-v16-summary.json')['effective_configuration'])")
common = once(common,
    "    assert metrics['axiom-wal-sync']['errors'] == '0'",
    "    assert all(int(v) == 0 for v in metrics['axiom-wal-sync'].values()), metrics['axiom-wal-sync']\n"
    "    assert '[axiom-wal-write-pipeline]' not in text\n"
    "    wal_io = [dict(re.findall(r'([\\w-]+)=([^ ]+)', line)) for line in text.splitlines()\n"
    "              if line.startswith('[axiom-io-foreground] class=wal-')]\n"
    "    assert {row['class'] for row in wal_io} == {'wal-wr', 'wal-fsync'}, wal_io\n"
    "    assert all(row['ops'] == row['bytes'] == '0' for row in wal_io), wal_io")
common = once(common, "return dict(state='PASS', sharing_enabled=True, sharing_exercised=peak > 0,",
              "return dict(state='PASS', wal_disabled=True, wal_sync=metrics['axiom-wal-sync'], wal_io=wal_io, sharing_enabled=True, sharing_exercised=peak > 0,")
common += '''

def waloff_config(configuration):
    assert configuration.startswith('AXIOM_CONFIG wal=enabled '), configuration
    return configuration.replace('AXIOM_CONFIG wal=enabled ', 'AXIOM_CONFIG wal=disabled ', 1)
'''
common = common.replace('sharing-only rerun', 'WAL-off rerun with sharing retained')
write('waloff_v16_common.py', common)

gdb = (R / 'preflight-sharing-constructor-v16.gdb').read_text()
gdb = once(gdb, '    print("CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION")',
    "    if not bool(config['disable_wal']):\n"
    "        raise RuntimeError('WAL is not disabled')\n"
    "    print('CONFIG_PREFLIGHT_WAL_DISABLED')\n"
    '    print("CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION")')
write('preflight-waloff-constructor-v16.gdb', gdb)

for letter in ORDER:
    shell = names((R / f'kv/run-sharing-{letter}-v16.sh').read_text())
    shell = once(shell, '-p axiom.page_cache_share_pipeline=true -s -load -run)',
                 '-p axiom.page_cache_share_pipeline=true -p axiom.disable_wal=true -s -load -run)')
    write(f'kv/run-waloff-{letter}-v16.sh', shell)
    for kind in ('kv_preflight', 'kv_candidate_guard', 'complete_kv', 'reopen_kv', 'preserve_completed_kv', 'monitor_kv'):
        text = names((R / f'{kind}_sharing_{letter}_v16.py').read_text())
        text = text.replace('Sharing-only rerun of frozen v16', 'WAL-off rerun of frozen v16 with sharing retained')
        text = text.replace('except cache sharing enabled.', 'except WAL disabled; sharing remains enabled.')
        write(f'{kind}_waloff_{letter}_v16.py', text)
    text = names((R / f'launch_sharing_{letter}_v16.py').read_text())
    text = once(text, "configuration='Same frozen v16 binary and per-workload configuration, with cache sharing enabled by explicit user request.'",
                      "configuration='Same frozen v16 binary and sharing-on per-workload configuration, with WAL disabled by explicit user request.'")
    text = once(text, f"control='kv-{letter}-v16-summary.json'", f"control='kv-sharing-{letter}-v16-summary.json'")
    write(f'launch_waloff_{letter}_v16.py', text)

for before, after in [('run_sharing_v16.py', 'run_waloff_v16.py'),
                      ('watch_sharing_resources_v16.py', 'watch_waloff_resources_v16.py'),
                      ('measure_kv_sharing_v16.py', 'measure_kv_waloff_v16.py'),
                      ('sharing_status_v16.py', 'waloff_status_v16.py')]:
    text = names((R / before).read_text())
    text = text.replace('SHARING_COMPLETE_AWAITING_REVIEW', 'WALOFF_COMPLETE_AWAITING_REVIEW')
    text = text.replace('ABCDEF', 'ABDEF').replace('abcdef', 'abdef')
    text = text.replace('A-F sharing-only comparison', 'A/B/D/E/F WAL-off comparison')
    write(after, text)

text = names((R / 'assess_sharing_v16.py').read_text())
text = once(text, "old = common.read(f'kv-{letter}-v16-summary.json')", "old = common.read(f'kv-sharing-{letter}-v16-summary.json')")
text = once(text, "assert data['effective_configuration'] == old['effective_configuration']",
             "assert data['effective_configuration'] == common.waloff_config(old['effective_configuration'])")
text = text.replace("list('ABCDEF')", "list('ABDEF')")
text = once(text, "configuration_changes={'axiom.page_cache_share_pipeline': [False, True]}",
             "configuration_changes={'axiom.disable_wal': [False, True]}, sharing_enabled=True, retained_readonly_workload='C: completed sharing-on WAL-on result, not rerun'")
text = text.replace('except sharing ON.', 'except WAL OFF; sharing ON in both.')
write('assess_waloff_v16.py', text)

# Record imported helpers, properties, and analysis dependencies as well.
written.extend(['prepare_waloff_v16.py', 'summarize_results.py', 'whole_pool_image.py',
                'preflight-constructor.gdb', 'kv/storage_pool_ycsb.properties'])
def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()
plan = dict(state='PREPARED_NOT_LAUNCHED', created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    authorization="User: now try turning the WAL off for today's runs for things that aren't read-only workloads",
    order=list(ORDER), records=1000000000,
    operations={letter: 30000000 if letter == 'e' else 1000000000 for letter in ORDER},
    configuration_changes={'axiom.disable_wal': [False, True]}, sharing_enabled=True, engine_changes=False,
    retained_readonly_workload=dict(workload='C', summary='kv-sharing-c-v16-summary.json', wal_disabled=False, rerun=False),
    binary_sha256=digest(R / 'ycsb-v16/ycsb'), source_manifest_sha256=digest(R / 'source-v16-manifest.json'),
    tools={name: digest(R / name) for name in written},
    control_summaries={f'kv-sharing-{letter}-v16-summary.json': digest(R / f'kv-sharing-{letter}-v16-summary.json') for letter in 'abcdef'},
    predecessor='Completed, reopened and archived sharing-f-v16; user-authorized fresh runs reuse benchmark scratch.',
    stop_authorization=None)
(R / 'waloff-v16-plan.json').write_text(json.dumps(plan, indent=2) + '\n')
print(json.dumps(dict(state=plan['state'], tools=len(plan['tools']), order=plan['order'], binary_sha256=plan['binary_sha256'])))
