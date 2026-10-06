#!/usr/bin/env python3
"""Validate the complete atomic row-replacement workload, including cleanup."""
import argparse
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def nonnegative(value, label):
    require(type(value) in (int, float) and math.isfinite(value) and value >= 0,
            f'invalid {label}: {value!r}')


def latency(sample, count, label):
    require(sample['count'] == count, f'{label} count differs')
    if count:
        for field in ('mean_us', 'max_us', 'p99_upper_us'):
            nonnegative(sample[field], f'{label}/{field}')
        require(sample['mean_us'] <= sample['max_us'] + 1e-9, f'{label} mean exceeds maximum')


def validate(path, expected=None):
    with Path(path).open() as stream:
        rows = [json.loads(line) for line in stream if line.strip()]
    require(rows and rows[0].get('event') == 'config', 'missing initial configuration')
    require(rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS',
            'missing final completion')
    config, complete = rows[0], rows[-1]
    require(config['driver'] == 'batch-replace-v1' and config['wal'] == 'off' and
            config['crash_durability_tested'] is False, 'incorrect capability claim')
    require(complete['retained_database'] == config['db'], 'database identity changed')
    for key, value in (expected or {}).items():
        require(config.get(key) == value, f'configuration mismatch: {key}')
    workers, rounds, count = (config[field] for field in ('workers', 'rounds', 'rows'))
    require(all(type(value) is int for value in (workers, rounds, count)) and
            1 <= workers <= 32 and rounds >= 0 and count >= 1, 'invalid workload dimensions')
    require(config['operations_per_batch'] == 2 * count and config['scanner_threads'] == 1,
            'work shape differs from protocol')
    allowed = {'config', 'progress', 'phase', 'maintenance', 'validation',
               'resources', 'disk_footprint', 'complete'}
    groups = {}
    for row in rows:
        require(row.get('event') in allowed, 'unexpected event or failure')
        groups.setdefault(row['event'], []).append(row)
    require(len(groups['config']) == len(groups['complete']) == len(groups.get('phase', [])) == 1,
            'duplicate boundaries or measured phases')
    phase = groups['phase'][0]
    batches = workers * rounds
    operations = batches * count * 2
    require(phase['phase'] == 'atomic-replace' and phase['batches'] == batches and
            phase['record_operations'] == operations, 'measured work differs')
    nonnegative(phase['seconds'], 'measurement seconds')
    require(phase['seconds'] > 0, 'zero measurement interval')
    for field, numerator in (('batches_s', batches), ('record_operations_s', operations)):
        require(math.isclose(phase[field], numerator / phase['seconds'], rel_tol=1e-9, abs_tol=1e-9),
                f'{field} does not match completed work')
    latency(phase['write'], batches, 'Write')
    latency(phase['build_and_write'], batches, 'build and Write')
    require(phase['scan_and_validate']['count'] > 0, 'scanner did no work')
    latency(phase['scan_and_validate'], phase['scan_and_validate']['count'], 'Scan and validate')
    nonnegative(phase['scanner_drain_seconds'], 'scanner drain')
    validations = groups.get('validation', [])
    require([row['phase'] for row in validations] == ['replaced', 'reopened', 'empty', 'empty-reopened'],
            'missing model/reopen checks')
    for row, live in zip(validations, (workers * count, workers * count, 0, 0)):
        require(row['status'] == 'PASS' and row['point_checks'] == workers * count * 2 and
                row['live_rows'] == live, 'model validation coverage differs')
    maintenance = ['open', 'fill', 'fill-flush', 'replace-flush', 'replace-validate',
                   'replace-close', 'replace-reopen', 'reopen-validate', 'delete-all',
                   'empty-flush', 'empty-validate', 'empty-close', 'empty-reopen',
                   'empty-reopen-validate', 'final-close']
    require([row['phase'] for row in groups.get('maintenance', [])] == maintenance,
            'missing maintenance or cleanup timing')
    for row in groups['maintenance']:
        nonnegative(row['seconds'], row['phase'])
    require([row['phase'] for row in groups.get('resources', [])] ==
            ['replace-before-close', 'empty-before-close'], 'missing resource samples')
    require([row['phase'] for row in groups.get('disk_footprint', [])] ==
            ['replace-closed', 'empty-closed', 'final-closed'], 'missing closed storage samples')
    for field in ('max_rss_kib', 'user_cpu_seconds', 'system_cpu_seconds',
                  'process_fs_input_blocks', 'process_fs_output_blocks'):
        nonnegative(complete[field], field)
    return {'status': 'PASS', 'driver': config['driver'], 'db': config['db'],
            'workers': workers, 'rounds': rounds, 'rows': count, 'measured_phase': phase,
            'maintenance_seconds': sum(row['seconds'] for row in groups['maintenance']),
            'max_rss_kib': complete['max_rss_kib']}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('jsonl', type=Path)
    parser.add_argument('--expected', type=Path)
    args = parser.parse_args()
    expected = json.loads(args.expected.read_text()) if args.expected else None
    print(json.dumps(validate(args.jsonl, expected), indent=2))
