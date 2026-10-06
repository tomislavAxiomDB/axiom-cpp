#!/usr/bin/env python3
"""Validate range workload counts, full model checks, cleanup and resources."""
import argparse
import json
import math
from pathlib import Path

from validate_batch_write import latency, nonnegative, require


def validate(path, expected=None):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines() if line.strip()]
    require(rows and rows[0].get('event') == 'config', 'missing initial configuration')
    require(rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS',
            'missing native completion')
    config, complete = rows[0], rows[-1]
    require(config['driver'] == 'range-delete-v1' and config['wal'] == 'off' and
            config['crash_durability_tested'] is False and
            config['engine_timing_instrumentation'] is False, 'incorrect capability/build claim')
    require(complete['retained_database'] == config['db'], 'database identity changed')
    for name, value in (expected or {}).items():
        require(config.get(name) == value, f'configuration mismatch: {name}')
    records, groups, width = (config[name] for name in ('records', 'groups', 'width'))
    require(all(type(n) is int for n in (records, groups, width)) and
            1 <= groups <= 32 and records >= groups and width >= 1, 'invalid dimensions')
    calls = sum((records // groups + (g < records % groups) + width - 1) // width
                for g in range(groups))
    require(config['range_calls'] == calls, 'configured range count differs from model')
    events = {}
    allowed = {'config', 'phase', 'progress', 'maintenance', 'validation',
               'resources', 'disk_footprint', 'complete'}
    for row in rows:
        require(row.get('event') in allowed, 'failure or unknown event')
        events.setdefault(row['event'], []).append(row)
    require(len(events['config']) == len(events['complete']) == 1, 'duplicate boundaries')
    phases = events.get('phase', [])
    require([row['phase'] for row in phases] == ['fill', 'range-delete'], 'missing measured phases')
    for phase, count in zip(phases, (records, calls)):
        require(phase['calls'] == count and phase['logical_keys'] == records, 'wrong measured work')
        nonnegative(phase['seconds'], 'phase seconds')
        require(phase['seconds'] > 0, 'empty measurement interval')
        for field, numerator in (('calls_s', count), ('logical_keys_s', records)):
            require(math.isclose(phase[field], numerator / phase['seconds'], rel_tol=1e-9),
                    f'incorrect rate: {field}')
        latency(phase['latency'], count, phase['phase'])
    validations = events.get('validation', [])
    require([row['phase'] for row in validations] ==
            ['filled', 'empty', 'empty-reopened', 'reused', 'reuse-reopened'], 'missing model check')
    for row, live in zip(validations, (records, 0, 0, groups, groups)):
        require(row['status'] == 'PASS' and row['point_checks'] == records and
                row['live_rows'] == row['scan_rows'] == live, 'incomplete model validation')
    maintenance = ['open', 'fill-flush', 'fill-validate', 'fill-close', 'fill-reopen',
                   'delete-flush', 'delete-validate', 'delete-close', 'delete-reopen',
                   'empty-reopen-validate', 'reuse', 'reuse-flush', 'reuse-validate',
                   'reuse-close', 'reuse-reopen', 'reuse-reopen-validate', 'final-close']
    require([row['phase'] for row in events.get('maintenance', [])] == maintenance,
            'missing cleanup/recovery timing')
    for row in events['maintenance']:
        nonnegative(row['seconds'], row['phase'])
    require([row['phase'] for row in events.get('resources', [])] ==
            ['filled', 'empty', 'reused'], 'missing resource samples')
    require([row['phase'] for row in events.get('disk_footprint', [])] ==
            ['filled', 'empty', 'reused', 'final'], 'missing closed storage samples')
    for row in events['resources']:
        for field in ('range_heap_requested_bytes', 'range_heap_peak_requested_bytes',
                      'range_io_requested_bytes', 'range_io_peak_requested_bytes',
                      'routing_bytes_without_fences', 'fence_bytes', 'physical_route_entries',
                      'bucket_probes', 'false_probes', 'stale_probes', 'get_and_scan_page_reads',
                      'process_whole_run_jobs', 'process_whole_runs', 'process_merge_pages_skipped',
                      'process_boundary_records_read', 'process_routes_retired'):
            nonnegative(row[field], field)
    for row in events['disk_footprint']:
        for field in ('files', 'apparent_bytes', 'allocated_bytes', 'sst_bytes', 'range_sidecar_bytes'):
            nonnegative(row[field], field)
    for field in ('max_rss_kib', 'user_cpu_seconds', 'system_cpu_seconds',
                  'process_fs_input_blocks', 'process_fs_output_blocks'):
        nonnegative(complete[field], field)
    return {'status': 'PASS', 'driver': config['driver'], 'db': config['db'],
            'records': records, 'groups': groups, 'range_calls': calls,
            'phases': phases, 'resources': events['resources'], 'disk_footprint': events['disk_footprint'],
            'maintenance_seconds': sum(row['seconds'] for row in events['maintenance']),
            'max_rss_kib': complete['max_rss_kib']}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('jsonl', type=Path)
    parser.add_argument('--expected', type=Path)
    args = parser.parse_args()
    expected = json.loads(args.expected.read_text()) if args.expected else None
    print(json.dumps(validate(args.jsonl, expected), indent=2))
