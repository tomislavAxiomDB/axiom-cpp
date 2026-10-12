#!/usr/bin/env python3
"""Validate complete queue/delete output, including work outside timed phases."""
import argparse
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def finite_nonnegative(value, label):
    require(type(value) in (int, float) and math.isfinite(value) and value >= 0,
            f"invalid {label}: {value!r}")


def validate(path, expected=None):
    with Path(path).open() as stream:
        rows = [json.loads(line) for line in stream if line.strip()]
    require(rows and rows[0].get('event') == 'config', 'missing initial config')
    require(rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS',
            'missing final completion')
    config = rows[0]
    require(config['driver'] == 'queue-delete-v1', 'unknown driver')
    require(config['crash_durability_tested'] is False, 'unexpected durability claim')
    require(config['wal'] in ('off', 'async'), 'unexpected WAL mode')
    for key, value in (expected or {}).items():
        require(config.get(key) == value, f'configuration mismatch: {key}')
    records, cycles, threads = (config[key] for key in ('records', 'queue_cycles', 'threads'))
    require(all(type(n) is int for n in (records, cycles, threads)) and
            1 <= threads <= 96 and records >= threads and cycles >= 0, 'invalid population')
    groups = {}
    allowed = {'config', 'progress', 'phase', 'maintenance', 'validation',
               'resources', 'disk_footprint', 'complete'}
    for row in rows:
        event = row.get('event')
        require(event in allowed, f'unexpected event: {event!r}')
        groups.setdefault(event, []).append(row)
    require(len(groups['config']) == len(groups['complete']) == 1, 'duplicate run boundaries')
    require(rows[-1]['retained_database'] == config['db'], 'database identity changed')

    written = records + cycles
    # A phase tuple is (name, logical count, Put, Delete, cycle, Get).
    phases = [('fill', records, records, 0, 0, 0),
              ('queue', cycles, cycles, cycles, cycles, 0),
              ('validate-points', written, 0, 0, 0, written),
              ('validate-points', written, 0, 0, 0, written),
              ('delete-all', records, 0, records, 0, 0),
              ('validate-points', written, 0, 0, 0, written),
              ('validate-points', written, 0, 0, 0, written),
              ('validate-points', written + threads, 0, 0, 0, written + threads)]
    actual_phases = groups.get('phase', [])
    require(len(actual_phases) == len(phases), 'incomplete or duplicate measured phases')
    for actual, (name, count, puts, deletes, pairs, gets) in zip(actual_phases, phases):
        require(actual['phase'] == name and actual['completed'] == count,
                f'phase order/count mismatch: {name}')
        seconds = actual['seconds']
        finite_nonnegative(seconds, name + ' seconds')
        require(seconds > 0, 'zero measurement interval')
        for field, wanted in zip(('put', 'delete', 'cycle', 'validation_get'),
                                 (puts, deletes, pairs, gets)):
            latency = actual[field]
            require(latency['count'] == wanted, f'{name}/{field} count mismatch')
            if wanted:
                for statistic in ('mean_us', 'max_us', 'p99_upper_us'):
                    finite_nonnegative(latency[statistic], f'{name}/{field}/{statistic}')
                require(latency['mean_us'] <= latency['max_us'] + 1e-9,
                        f'{name}/{field} mean exceeds maximum')
        for field, wanted in (('logical_ops_s', count / seconds),
                              ('api_calls_s', (puts + deletes + gets) / seconds)):
            require(math.isclose(actual[field], wanted, rel_tol=1e-9, abs_tol=1e-9),
                    f'{name}/{field} rate does not match completed work')

    validations = groups.get('validation', [])
    require(len(validations) == 5, 'all five model validations are required')
    for row, live in zip(validations, (records, records, 0, 0, threads)):
        require(row['status'] == 'PASS' and row['live_scan_keys'] == live,
                'live scan validation mismatch')
    require([r['point_checks'] for r in validations] ==
            [written] * 4 + [written + threads], 'point validation coverage mismatch')

    maintenance = ['open', 'fill-flush', 'queue-flush', 'queue-validate',
                   'queue-close', 'queue-reopen', 'queue-reopen-validate',
                   'empty-flush', 'empty-validate', 'empty-close', 'empty-reopen',
                   'empty-reopen-validate', 'reuse-close', 'reuse-reopen',
                   'reuse-validate', 'final-close']
    require([r['phase'] for r in groups.get('maintenance', [])] == maintenance,
            'missing or out-of-order maintenance/close measurements')
    for row in groups['maintenance']:
        finite_nonnegative(row['seconds'], row['phase'] + ' seconds')
    require([r['phase'] for r in groups.get('resources', [])] ==
            ['queue-before-close', 'empty-before-close', 'reuse-before-close'],
            'missing routing/read samples')
    require([r['phase'] for r in groups.get('disk_footprint', [])] ==
            ['queue-closed', 'empty-closed', 'final-closed'], 'missing closed storage samples')
    for field in ('max_rss_kib', 'user_cpu_seconds', 'system_cpu_seconds',
                  'process_fs_input_blocks', 'process_fs_output_blocks'):
        finite_nonnegative(rows[-1][field], field)
    return {'status': 'PASS', 'driver': config['driver'], 'db': config['db'],
            'records': records, 'queue_cycles': cycles, 'threads': threads,
            'wal': config['wal'], 'validation_records': len(validations),
            'measured_phases': actual_phases,
            'maintenance_seconds': sum(row['seconds'] for row in groups['maintenance']),
            'max_rss_kib': rows[-1]['max_rss_kib']}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('jsonl', type=Path)
    parser.add_argument('--expected', type=Path, help='JSON object of required config fields')
    args = parser.parse_args()
    expected = json.loads(args.expected.read_text()) if args.expected else None
    print(json.dumps(validate(args.jsonl, expected), indent=2))
