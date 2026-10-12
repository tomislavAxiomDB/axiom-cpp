"""Validate shared graph workload accounting, model coverage and completion."""
import argparse
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate(path):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines()]
    require(rows and rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS', 'missing native completion')
    require(not any(row.get('event') == 'failure' for row in rows), 'native failure')
    configs = [row for row in rows if row.get('event') == 'config']
    require(len(configs) == 1, 'configuration count')
    config = configs[0]
    require(config['driver'] == 'graph-v1' and config['public_api'], 'incorrect workload/API')
    records, degree = config['records'], config['maximum_out_degree']
    vertices = (records + degree) // (degree + 1)
    require(config['vertices'] == vertices and config['edges'] == records - vertices, 'graph population accounting')
    require(config['key_bytes'] == {'vertex': 9, 'edge': 21}, 'graph key layout')
    if config['profile'] == 'validated-production-v1':
        from snapshot_profile import check_config
        check_config(config, config['engine'])
        require(config['writers'] == 16 and config['read_callers'] == 96 and config['read_seconds'] == 60, 'caller/duration drift')
    else:
        require(config['profile'] == 'correctness-fixture' and records <= 100003 and config['read_seconds'] == 0, 'fixture scope')
    phases = [row for row in rows if row.get('event') == 'phase']
    expected_phases = ['load', 'vertex-get'] + [f'{kind}{length}' for length in config['scan_lengths'] for kind in ('adjacency', 'traversal')]
    require([row['phase'] for row in phases] == expected_phases, 'missing/duplicate/out-of-order phase')
    for phase in phases:
        calls, seconds = phase['calls'], phase['seconds']
        require(calls > 0 and math.isfinite(seconds) and seconds > 0, 'invalid phase duration/count')
        require(phase['measurement'] == 'aggregate-closed-loop', 'not aggregate system throughput')
        callers = config['writers'] if phase['phase'] == 'load' else config['read_callers']
        require(phase['callers'] == callers and len(phase['caller_calls']) == callers and sum(phase['caller_calls']) == calls, 'caller accounting')
        require(phase['latency']['count'] == calls, 'latency coverage')
        require(math.isclose(phase['calls_s'], calls / seconds, rel_tol=1e-9), 'call rate accounting')
        require(math.isclose(phase['records_s'], phase['records'] / seconds, rel_tol=1e-9), 'record rate accounting')
        minimum = records if phase['phase'] == 'load' else config['queries']
        require(calls >= minimum, 'unfinished workload')
        if phase['phase'] == 'load':
            require(calls == records and phase['records'] == records, 'load population changed')
        else:
            require(seconds >= config['read_seconds'], 'timed phase ended early')
            if not config['read_seconds']:
                require(calls == minimum, 'fixture query count changed')
            if phase['phase'] == 'vertex-get':
                require(phase['records'] == calls, 'point read accounting')
            else:
                prefix = 'traversal' if phase['phase'].startswith('traversal') else 'adjacency'
                length = int(phase['phase'][len(prefix):])
                require(0 <= phase['records'] <= calls * min(length, degree) * (2 if prefix == 'traversal' else 1), 'scan record bounds')
    validations = [row for row in rows if row.get('event') == 'validation']
    require([row['stage'] for row in validations] == ['loaded', 'reopened'], 'missing load/reopen validation')
    count = config['validation_keys'] or records
    for row in validations:
        require(row['status'] == 'PASS' and row['point_checks'] == count, 'model validation count')
        require(row['mode'] == ('exhaustive' if count == records else 'sampled'), 'incorrect validation claim')
        require(row['scanned_records'] == (records if count == records else 0), 'complete graph scan missing')
    maintenance = [row for row in rows if row.get('event') == 'maintenance']
    require([row['phase'] for row in maintenance] == ['open', 'flush', 'close', 'reopen', 'final-close'], 'maintenance costs missing')
    require(all(math.isfinite(row['seconds']) and row['seconds'] >= 0 for row in maintenance), 'invalid maintenance duration')
    resources = [row for row in rows if row.get('event') == 'resources']
    require(len(resources) == 2 + 2 * len(config['scan_lengths']), 'resource coverage missing')
    require(rows[-1]['peak_rss_kib'] > 0, 'RSS missing')
    return {'status': 'PASS', 'engine': config['engine'], 'records': records, 'vertices': vertices, 'edges': records - vertices, 'phases': len(phases)}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('output')
    args = parser.parse_args()
    print(json.dumps(validate(args.output), sort_keys=True))
