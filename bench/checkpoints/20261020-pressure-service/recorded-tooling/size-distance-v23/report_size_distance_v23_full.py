#!/usr/bin/env python3
"""Report only fully validated arms from the ordered 5B rerun."""
import csv
import datetime
import io
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent
SERIES = ROOT / 'ycsb-size-distance-v23-full5b'
DESTINATIONS = [ROOT, Path('/home/ubuntu/axiom-pressure-service-results.20261020'),
                Path('/home/ubuntu/axiom-pressure-service/bench/checkpoints/20261020-pressure-service')]


def read(path):
    return json.loads(path.read_text())


def historical(path):
    data = read(path)
    metrics = data['metrics']
    assert data['validation'] == 'PASS'
    return {'packet': str(path.parent),
            'records': data['records'], 'operations': data['transactions'],
            'ops_s': metrics['Run throughput(ops/sec)'],
            'load_ops_s': metrics['Load throughput(ops/sec)'],
            'load_seconds': metrics['Load runtime(sec)'],
            'workload_seconds': metrics['Run runtime(sec)'],
            'cleanup_seconds': metrics['Run cleanup(sec)'],
            'peak_rss_kib': data['whole_process_resources']['Maximum resident set size (kbytes)']}


def main():
    latest = read(ROOT / 'latest-axiom-rocks-comparison.json')
    plan = read(SERIES / 'plan.json')
    rows = []
    for letter in 'ABCDEF':
        packet = SERIES / (letter.lower() + '5b')
        old_root = ('axiom-shared-cache-idle.20260923.tdwb42h0' if letter in 'ABCD'
                    else 'axiom-shared-cache-ef.20260923.3pt1_wi1')
        old = historical(Path('/home/ubuntu') / old_root / 'runs' / letter / 'summary.json')
        rocks = latest['rocksdb_wal_on'][letter]
        row = {'workload': letter, 'september_axiom': old, 'rocks_wal_on_async': rocks,
               'current': None, 'current_state': 'PENDING'}
        status_path = packet / 'run-status.json'
        status = read(status_path) if status_path.exists() else {}
        row['current_state'] = status.get('state', 'PENDING')
        if status.get('state') == 'PASS':
            assert status['permission_restore'] == 'PASS'
            data = read(packet / 'summary.json')
            assert data['state'] == 'PASS' and data['exit_status'] == 0 and data['reopen'] == 'PASS'
            assert read(packet / 'native-result.json')['returncode'] == 0
            assert read(packet / 'reopen-native-result.json')['returncode'] == 0
            archive = read(packet / 'archive.json')
            assert archive['state'] == 'VERIFIED'
            phases = data['phases']
            cur = {'packet': str(packet), 'records': data['records'],
                   'operations': phases['run']['operations'],
                   'ops_s': phases['run']['ops_s'], 'load_ops_s': phases['load']['ops_s'],
                   'load_seconds': phases['load']['seconds'],
                   'workload_seconds': phases['run']['seconds'],
                   'cleanup_seconds': phases['run']['cleanup_seconds'],
                   'peak_rss_kib': data['peak_rss_kib'],
                   'routing_memory': data['axiom-routing-memory'],
                   'routing_fpr': data['axiom-routing-fpr'],
                   'scan': data['axiom-scan'], 'latency': data['final_latency_line'],
                   'archive': archive}
            assert cur['records'] == old['records'] == 5000000000
            assert cur['operations'] == old['operations']
            row['current'] = cur
            row['vs_september_percent'] = {key: 100 * (cur[key] / old[key] - 1)
                                          for key in ('ops_s', 'load_ops_s', 'peak_rss_kib')}
            phase_keys = ('load_seconds', 'workload_seconds', 'cleanup_seconds')
            row['vs_september_percent']['total_phase_seconds'] = 100 * (
                sum(cur[k] for k in phase_keys) / sum(old[k] for k in phase_keys) - 1)
        rows.append(row)
    result = {
        'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'series': str(SERIES), 'rows': rows,
        'complete': all(row['current_state'] == 'PASS' for row in rows),
        'source_manifest': str(ROOT / 'source-v23-manifest.json'),
        'configuration': 'Fresh5B each; A/B/D/F1B operations,C500M,E200M. WAL OFF, sharing ON, rolling bottom ON, pressure scheduler ON, target FPR5%; all other September settings preserved.',
        'comparability': [
            'September Axiom used pressure scheduler OFF and target FPR2.5%; these are the explicitly authorized current differences.',
            'Rocks rows have WAL ON with asynchronous acknowledgement; do not describe them as identical durability to current WAL-OFF Axiom.',
            'Independent runs and random streams; single-run differences do not establish statistical significance.',
            'A/E gate runs are separate from this subsequent full A-F rerun; no gate result substitutes for a pending arm.'
        ],
        'matched_wal_off_rocks_A': latest['rocksdb_wal_off'].get('A'),
        'synchronous_transactions': latest['transactions_synchronous'],
    }
    output = io.StringIO()
    writer = csv.writer(output)
    writer.writerow(['workload','state','current_ops_s','current_peak_rss_GiB','september_ops_s','september_peak_rss_GiB','rocks_WAL_ON_async_ops_s','rocks_peak_rss_GiB','current_load_ops_s','current_cleanup_seconds'])
    for row in rows:
        cur, old, rocks = row['current'], row['september_axiom'], row['rocks_wal_on_async']
        writer.writerow([row['workload'], row['current_state'],
                         cur['ops_s'] if cur else '', cur['peak_rss_kib']/1048576 if cur else '',
                         old['ops_s'], old['peak_rss_kib']/1048576,
                         rocks['ops_s'], rocks['peak_rss_kib']/1048576,
                         cur['load_ops_s'] if cur else '', cur['cleanup_seconds'] if cur else ''])
    for destination in DESTINATIONS:
        (destination/'size-distance-v23-full5b-comparison.json').write_text(json.dumps(result,indent=2)+'\n')
        (destination/'size-distance-v23-full5b-comparison.csv').write_text(output.getvalue())
    print(output.getvalue(), end='')


if __name__ == '__main__':
    main()
