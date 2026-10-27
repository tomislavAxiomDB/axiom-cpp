#!/usr/bin/env python3
"""Completed full-campaign arms versus retained September/Rocks evidence."""
import argparse
import csv
from datetime import datetime, timezone
import io
import json
from pathlib import Path
import sys
sys.dont_write_bytecode = True
import validate_plan as guard
P = Path(__file__).resolve().parent


def sources():
    september = guard.read(P / 'september-references.json')
    rocks = guard.read(P / 'rocks-references.json')
    for row in september['rows']:
        for path, sha in row['receipts'].items():
            assert guard.digest(path) == sha, 'historical receipt changed: ' + path
    for row in rocks['rows']:
        for receipt in row['checked_receipts'].values():
            assert guard.digest(receipt['path']) == receipt['sha256'], 'Rocks receipt changed: ' + receipt['path']
        assert row['validation'] == 'PASS' and row['native_exit'] == 0
    return september, rocks


def transactions(require_complete=False):
    reference = guard.read(P / 'tx-references.json')
    rocks = reference['rocksdb']
    for name in ('plan.json','summary.json','completion-assessment.json','relational_mixed_profile.json',
                 'snapshot_production_profile.json','validation.log','calibration-before.log','calibration-after.log'):
        receipt = rocks['receipt_checks'][name]
        assert guard.digest(receipt['path']) == receipt['sha256'], 'Rocks TX receipt changed: ' + name
    packet = guard.F / 'tx'
    acceptance_path = packet / 'acceptance.json'
    acceptance = guard.read(acceptance_path) if acceptance_path.exists() else {}
    current = None
    if acceptance.get('state') == 'ACCEPTED':
        guard.prior.validate_tx_plan()
        status = guard.read(packet / 'run-status.json'); summary = guard.read(packet / 'summary.json')
        assert status['state'] == 'PASS' and status['returncode'] == 0 and status['permission_restore'] == 'PASS'
        assert summary['state'] == 'PASS' and summary['complete']['status'] == 'PASS'
        assert guard.read(packet / 'validation.log')['status'] == 'PASS'
        current = {'state': 'ACCEPTED', 'version': 'pipeline-profile-v32', 'packet': str(packet),
            'committed_s': summary['committed_s'], 'peak_rss_kib': summary['peak_rss_kib'],
            'native_exit_status': 0, 'durability': 'WAL ON, synchronous transaction acknowledgement',
            'measurement': {key: summary['measurement'][key] for key in
                ('committed','attempts','conflicts','seconds','callers','latency_committed')},
            'summary_sha256': guard.digest(packet / 'summary.json'),
            'acceptance_sha256': guard.digest(acceptance_path)}
        assert current['measurement']['callers'] == reference['workload_contract']['transaction_callers']
    if require_complete:
        assert current is not None, 'accepted current original synchronous TX result is required'
    return {'axiom':current, 'rocksdb':rocks, 'workload_contract':reference['workload_contract'],
        'isolation':reference['isolation'], 'durability':reference['durability'],
        'calibration':reference['calibration'], 'caveats':reference['caveats'],
        'provenance':str(P/'tx-references.json')}


def collect(require_complete=False):
    september, rocks = sources()
    old = {r['workload']: r for r in september['rows']}
    wal_on = {r['workload']: r for r in rocks['rows'] if r['durability'] == 'wal_on_async'}
    wal_off = {r['workload']: r for r in rocks['rows'] if r['durability'] == 'wal_off'}
    rows = []
    series_path = P / 'series-status.json'
    series = guard.read(series_path) if series_path.exists() else {}
    completed = series.get('completed', [])
    for name in guard.read(P / 'plan.json')['order']:
        plan = guard.validate_plan(name); letter = plan['workload']; packet = P / name
        state_path = packet / 'run-status.json'
        status = guard.read(state_path) if state_path.exists() else {}
        row = {'workload': letter, 'state': status.get('state', 'PENDING'),
               'current': None, 'september_axiom_wal_off': old[letter], 'rocks_wal_on_async': wal_on[letter],
               'rocks_wal_off': wal_off.get(letter)}
        for reference in (old[letter], wal_on[letter], wal_off.get(letter)):
            if reference:
                assert reference['records'] == plan['records'] and reference['operations'] == plan['operations']
        if name in completed:
            assert status['state'] == 'PASS' and status['permission_restore'] == 'PASS'
            data = guard.read(packet / 'summary.json'); phases = data['phases']
            assert data['state'] == 'PASS' and data['reopen'] == 'PASS' and data['exit_status'] == 0
            assert data['retained_files_unchanged'] is True and data['sharing_validation']['state'] == 'PASS'
            assert not data['errors'] and data['effective_configuration'] == plan['expected_configuration']
            for prefix in ('', 'reopen-'):
                assert guard.read(packet / (prefix + 'native-result.json'))['returncode'] == 0
            archive = guard.read(packet / 'archive.json'); assert archive['state'] == 'VERIFIED'
            current = {'packet': str(packet), 'records': phases['load']['operations'],
                'operations': phases['run']['operations'], 'ops_s': phases['run']['ops_s'],
                'load_ops_s': phases['load']['ops_s'], 'load_seconds': phases['load']['seconds'],
                'workload_seconds': phases['run']['seconds'], 'cleanup_seconds': phases['run']['cleanup_seconds'],
                'peak_rss_kib': data['peak_rss_kib'], 'durability': 'wal_off',
                'routing_memory': data.get('axiom-routing-memory'), 'routing_fpr': data.get('axiom-routing-fpr'),
                'scan': data.get('axiom-scan'), 'latency': data['final_latency_line'],
                'validation': 'PASS', 'archive': archive, 'summary_sha256': guard.digest(packet / 'summary.json')}
            assert current['records'] == plan['records'] and current['operations'] == plan['operations']
            row['current'] = current
            row['vs_september_percent'] = {key: 100 * (current[key] / old[letter][key] - 1)
                for key in ('ops_s', 'load_ops_s', 'peak_rss_kib')}
            durations = ('load_seconds', 'workload_seconds', 'cleanup_seconds')
            row['vs_september_percent']['total_phase_seconds'] = 100 * (
                sum(current[key] for key in durations) / sum(old[letter][key] for key in durations) - 1)
        rows.append(row)
    complete = all(row['current'] is not None for row in rows)
    if require_complete:
        assert complete, 'full A-F campaign is incomplete; no acceptance-arm substitution'
    return {'utc': datetime.now(timezone.utc).isoformat(), 'series': str(P), 'complete': complete,
        'rows': rows, 'transactions_synchronous': transactions(require_complete), 'source_manifest': str(guard.R / 'source-v32-manifest.json'),
        'configuration': 'Fresh5B each; A/B/D/F1B logical operations,C500M,E200M;16 load/96 run clients. Current WAL OFF, sharing ON, rolling ON, pressure ON, FPR5%; remaining September parameters unchanged.',
        'comparability': september['caveats'] + rocks['caveats'],
        'rocks_common_configuration': rocks['common_settings'],
        'reference_provenance': [str(P / 'september-references.json'), str(P / 'rocks-references.json')],
        'completion_scope': 'Only this full A-F campaign. Earlier acceptance A/E are separate evidence. Completion does not establish the broader optimization/evaluation objective.'}


def write_report(require_complete=False):
    data = collect(require_complete)
    columns = ['workload', 'state', 'v32_WAL_OFF_ops_s', 'v32_peak_RSS_GiB', 'Sept_WAL_OFF_ops_s',
        'Sept_peak_RSS_GiB', 'Rocks_WAL_ON_async_ops_s', 'Rocks_peak_RSS_GiB',
        'v32_load_ops_s', 'Sept_load_ops_s', 'Rocks_load_ops_s', 'v32_cleanup_seconds',
        'Sept_cleanup_seconds', 'Rocks_cleanup_seconds']
    output = io.StringIO(); writer = csv.writer(output); writer.writerow(columns)
    table = []
    for row in data['rows']:
        current, old, rocks = row['current'], row['september_axiom_wal_off'], row['rocks_wal_on_async']
        fields = [row['workload'], row['state'], current['ops_s'] if current else '',
            current['peak_rss_kib']/1048576 if current else '', old['ops_s'], old['peak_rss_kib']/1048576,
            rocks['ops_s'], rocks['peak_rss_kib']/1048576, current['load_ops_s'] if current else '',
            old['load_ops_s'], rocks['load_ops_s'], current['cleanup_seconds'] if current else '',
            old['cleanup_seconds'], rocks['cleanup_seconds']]
        writer.writerow(fields)
        table.append([str(fields[0]), str(fields[1]), f"{fields[2]:,.0f}" if current else 'pending',
            f"{fields[3]:.3f}" if current else '-', f"{fields[4]:,.0f}", f"{fields[5]:.3f}",
            f"{fields[6]:,.0f}", f"{fields[7]:.3f}"])
    header = ['Arm','State','v32 WALoff ops/s','RSS GiB','Sept WALoff ops/s','RSS GiB','Rocks WALon async ops/s','RSS GiB']
    widths = [max(len(values[i]) for values in [header]+table) for i in range(len(header))]
    text = '\n'.join(' | '.join(value.ljust(widths[i]) for i, value in enumerate(values)) for values in [header]+table)
    off = next(row['rocks_wal_off'] for row in data['rows'] if row['workload'] == 'A')
    text += f"\n\nSeparate Rocks WAL-OFF A: {off['ops_s']:,.0f} ops/s, peak RSS {off['peak_rss_kib']/1048576:.3f} GiB. No WAL-OFF B-F references.\n\n"
    tx = data['transactions_synchronous']; current_tx = tx['axiom']; rocks_tx = tx['rocksdb']
    text += 'Synchronous transactions (separate durability category)\n'
    text += 'Engine                 | Committed tx/s | Peak RSS GiB | Validation / exit\n'
    text += ('Axiom v32               | ' + (f"{current_tx['committed_s']:,.1f} | {current_tx['peak_rss_kib']/1048576:.3f} | accepted, exit 0" if current_tx else 'pending | - | awaiting accepted original TX') + '\n')
    text += f"RocksDB                 | {rocks_tx['committed_s']:,.1f} | {rocks_tx['peak_rss_kib']/1048576:.3f} | model/reopen PASS; native exit unknown\n\n"
    text += 'TX: 999,561,142 initial entries; 96 callers; 600s warmup + 1800s measurement; weights 45/43/4/4/4 for new-order/payment/order-status/delivery/stock-level. WAL ON and synchronous acknowledgement on both writing transaction paths. Snapshot reads with tracked point-write conflicts; serializable=false, no general predicate validation; TPC-C-style, not compliant TPC-C.\n'
    text += 'TX peak RSS includes load, warmup, measurement, validation and reopen in the same process. YCSB reopen runs in a separate process.\n'
    text += 'Rocks TX observer lost native exit status; validation/reopen and native completion output passed. Calibration write bandwidth changed 3274.3 to 2371.4 MB/s and concurrent total bandwidth 3303.6 to 2023.5 MB/s. Different engine memory/allocator/storage profiles and physical devices remain.\n\n'
    text += '\n'.join('- ' + caveat for caveat in data['comparability']) + '\n'
    tx_csv = io.StringIO(); tx_writer=csv.writer(tx_csv)
    tx_writer.writerow(['engine','durability','committed_tx_s','peak_rss_GiB','state','native_exit_status'])
    tx_writer.writerow(['Axiom v32','WAL ON synchronous',current_tx['committed_s'] if current_tx else '',
        current_tx['peak_rss_kib']/1048576 if current_tx else '', 'ACCEPTED' if current_tx else 'PENDING',0 if current_tx else ''])
    tx_writer.writerow(['RocksDB','WAL ON synchronous',rocks_tx['committed_s'],rocks_tx['peak_rss_kib']/1048576,
        rocks_tx['state'],'UNKNOWN'])
    (P/'tx-comparison.csv').write_text(tx_csv.getvalue())
    for suffix, content in [('json',json.dumps(data,indent=2)+'\n'),('csv',output.getvalue()),('txt',text)]:
        path = P / ('comparison.'+suffix); tmp = path.with_name(path.name+'.tmp');tmp.write_text(content);tmp.replace(path)
    return data


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--require-complete', action='store_true')
    args = parser.parse_args()
    result = write_report(args.require_complete)
    print(json.dumps({'complete': result['complete'], 'table':str(P/'comparison.txt'),'json':str(P/'comparison.json')}))
