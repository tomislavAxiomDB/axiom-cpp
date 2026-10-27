#!/usr/bin/env python3
"""Preserve read-only RSS observations without claiming an exact peak attribution."""
import datetime
import hashlib
import json
from pathlib import Path
import shutil
import tarfile

R = Path(__file__).resolve().parent
D = R / 'rss-diagnostics'
P = Path('/home/ubuntu/axiom-pressure-service-results.20261020')
C = Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def group(row):
    rss = row['rss_kib']
    groups = dict(
        routing=sum(v for k, v in rss.items() if k.startswith('rinne_') or k in ('axiom_trl_topology', 'axiom_trl_work', 'axiom_route_scratch')),
        memtables=sum(v for k, v in rss.items() if k.startswith('axiom_memtable_')),
        read_buffers=rss['axiom_reader_buffers'],
        glibc_arenas=sum(rss[k] for k in ('heap', 'glibc_nonmain_arenas', 'glibc_nonmain_arena_reservations')),
        other_anonymous=sum(v for k, v in rss.items() if k.startswith('anonymous_') or k == 'named_anonymous_other'),
        stacks=rss['thread_stacks'] + rss['thread_stack_guards'])
    groups['remaining'] = rss['total'] - sum(groups.values())
    return dict(utc=row['utc'], rss_kib=rss['total'], categories_kib=groups, capture_us=row['capture_us'])


state = json.loads((D / 'f-v17-observer-status.json').read_text())
assert state['state'] == 'EXITED', 'Do not archive an active observation stream.'
rows = [json.loads(line) for line in (D / 'f-v17-resident-categories.jsonl').read_text().splitlines()]
assert rows and state['captures'] == len(rows) and state['failed_captures'] == 0
assert all(row['valid'] and row['returncode'] == 0 and row['classified_kib'] == row['rss_kib']['total'] for row in rows)
summary = json.loads((R / 'kv-waloff-f-v17-summary.json').read_text())
assert summary['exit_status'] == 0
peak = max(rows, key=lambda row: row['rss_kib']['total'])
before = next(row for row in rows if row['utc'] == '2026-10-21T20:17:43.329713+00:00')
after = next(row for row in rows if row['utc'] == '2026-10-21T20:17:51.856451+00:00')
before_groups, after_groups = group(before), group(after)
duration = (datetime.datetime.fromisoformat(state['finished_utc']) - datetime.datetime.fromisoformat(state['started_utc'])).total_seconds()
out = dict(state='OBSERVATIONS_PRESERVED', recorded_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
    observer=state, duration_seconds=duration,
    capture_total_seconds=sum(row['capture_us'] for row in rows) / 1e6,
    capture_time_fraction=sum(row['capture_us'] for row in rows) / 1e6 / duration,
    max_single_capture_us=max(row['capture_us'] for row in rows),
    max_single_ioctl_ns=max(row['max_ioctl_ns'] for row in rows),
    kernel_peak_rss_kib=summary['peak_rss_kib'], highest_captured_residency=group(peak),
    observed_buffer_overlap_interval=dict(before=before_groups, after=after_groups,
        rss_change_kib=after_groups['rss_kib']-before_groups['rss_kib'],
        category_changes_kib={key:after_groups['categories_kib'][key]-before_groups['categories_kib'][key] for key in before_groups['categories_kib']}),
    limits=['Started after load, so cannot reconstruct the load peak.',
        'Captures traverse mappings over tens of milliseconds; neither VMA classification nor /proc status is an atomic process snapshot.',
        'The exact kernel RSS high-water mark may fall between captures.',
        'Anonymous mappings and glibc arenas do not identify every owning object.',
        'Capture wall time is measured observer cost, not a measurement of slowdown imposed on the benchmark.',
        'Only F OFF received this additional read-only observation; report it as a comparison difference.',
        'A sampled within-run increase does not by itself explain the entire WAL-on/off peak difference.'])
target = R / 'rss-diagnostics-assessment.json'
target.write_text(json.dumps(out, indent=2) + '\n')
files = list(D.rglob('*')) + [target, R/'analyze_waloff_rss.py', R/'rss-attribution-waloff.json', Path(__file__), R/'rss-attribution-waloff-initial-unvalidated-observer-coverage.json']
files = sorted(path for path in files if path.is_file())
hashes = {str(path.relative_to(R)): digest(path) for path in files}
archive = P / 'rss-diagnostics-waloff-20261021.tar.gz'
assert not archive.exists(), 'Preserve existing evidence; do not overwrite an archive.'
with tarfile.open(archive, 'w:gz') as tar:
    for path in files:
        tar.add(path, arcname=str(path.relative_to(R)), recursive=False)
with tarfile.open(archive, 'r:gz') as tar:
    actual = {member.name: hashlib.sha256(tar.extractfile(member).read()).hexdigest() for member in tar.getmembers() if member.isfile()}
assert actual == hashes
receipt = dict(state='VERIFIED', archive=str(archive), sha256=digest(archive), bytes=archive.stat().st_size, members_sha256=hashes)
receipt_path = R / 'rss-diagnostics-archive.json'
receipt_path.write_text(json.dumps(receipt, indent=2) + '\n')
for directory in (P, C):
    for path in (target, receipt_path, R/'rss-attribution-waloff.json'):
        shutil.copy2(path, directory/path.name)
    tools = directory/'recorded-tooling/rss-diagnostics'
    tools.mkdir(parents=True, exist_ok=True)
    for path in (Path(__file__), R/'analyze_waloff_rss.py', D/'watch_f.py', D/'sample_external.cpp', D/'process_memory_external.cpp'):
        shutil.copy2(path, tools/path.name)
print(json.dumps({key:value for key,value in receipt.items() if key != 'members_sha256'}))
