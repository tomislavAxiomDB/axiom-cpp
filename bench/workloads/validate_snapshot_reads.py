"""Validate the complete native snapshot workload transcript against its model."""
import json
import math
from pathlib import Path
from snapshot_profile import check_config, PROFILE_NAME


def mix(x):
    mask = (1 << 64) - 1
    x = (x + 0x9e3779b97f4a7c15) & mask
    x = ((x ^ (x >> 30)) * 0xbf58476d1ce4e5b9) & mask
    x = ((x ^ (x >> 27)) * 0x94d049bb133111eb) & mask
    return x ^ (x >> 31)


def live_prefix(end, version, records, stride):
    if version in (0, 3):
        return end
    step = math.lcm(stride, 11 if version == 1 else 7)
    live = end - (end + step - 1) // step
    if version == 2:
        first = records // 3
        stop = min(end, first + max(1, records // 10))
        if stop > first:
            live -= stop - first - ((stop + step - 1) // step - (first + step - 1) // step)
    return live


def validation_row(i, records, checks):
    if checks == records:
        return i
    first = records // 3
    end = first + max(1, records // 10)
    boundaries = (0, records - 1, first, end - 1, end, max(0, first - 1))
    return boundaries[i] % records if i < 6 else mix(i + 0x12345678) % records


def validate_reopen(path, expected):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines()]
    if not rows or any(row['event'] == 'failure' for row in rows):
        raise ValueError('failed or missing reopen transcript')
    events = [row['event'] for row in rows if row['event'] != 'progress']
    if events != ['config', 'phase_start', 'maintenance', 'validation',
                  'maintenance', 'resources', 'maintenance', 'complete']:
        raise ValueError('unexpected reopen transcript event order')
    config = rows[0]
    if (config.get('event') != 'config' or config.get('driver') != 'snapshot-reopen-v1' or
            config.get('data_version') != 3 or config.get('read_measurement') != 'not-measured' or
            config.get('validation_callers') != 1):
        raise ValueError('wrong reopen driver or retained data version')
    for key, value in expected.items():
        if config.get(key) != value:
            raise ValueError(f'reopen configuration differs: {key}')
    if config['profile'] == PROFILE_NAME:
        check_config(config, config['engine'])
    elif config['profile'] != 'correctness-fixture' or config['records'] > 100003:
        raise ValueError('invalid reopen qualification profile')
    maintenance = [row for row in rows if row['event'] == 'maintenance']
    if [row['phase'] for row in maintenance] != ['reopen', 'validate-reopened', 'final-close']:
        raise ValueError('incomplete reopen lifecycle')
    if any(not math.isfinite(row['seconds']) or row['seconds'] < 0 for row in maintenance):
        raise ValueError('invalid reopen lifecycle duration')
    if maintenance[0]['seconds'] <= 0:
        raise ValueError('reopen duration must be positive')
    validations = [row for row in rows if row['event'] == 'validation']
    n = config['records']
    checks = config['validation_keys'] or n
    scanned = n if checks == n else sum(
        min(16, n - validation_row(i, n, checks)) for i in range(min(checks, 1000)))
    wanted = {'phase': 'validate-reopened', 'version': 3, 'status': 'PASS',
              'scope': 'full' if checks == n else 'sampled', 'point_checks': checks,
              'live_rows': checks, 'scan_rows': scanned}
    if len(validations) != 1 or any(validations[0].get(key) != value for key, value in wanted.items()):
        raise ValueError('incorrect retained-data model validation')
    resources = [row for row in rows if row['event'] == 'resources']
    error_key = 'reclamation_errors' if config['engine'] == 'axiom' else 'background_errors'
    if (len(resources) != 1 or resources[0]['phase'] != 'reopened' or
            resources[0]['snapshots'] != 0 or resources[0][error_key] != 0):
        raise ValueError('reopen resource or reclamation failure')
    if any(row['event'] == 'phase' for row in rows):
        raise ValueError('reopen-only driver executed a read/write workload')
    completed = [row for row in rows if row['event'] == 'complete']
    if len(completed) != 1 or rows[-1] != completed[0] or completed[0]['status'] != 'PASS':
        raise ValueError('missing successful final close')
    return {'status': 'PASS', 'reopen_seconds': maintenance[0]['seconds'],
            'model_checks': 1, **completed[0]}


def validate(path, expected):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines()]
    if any(row['event'] == 'failure' for row in rows):
        raise ValueError('native failure event')
    configs = [row for row in rows if row['event'] == 'config']
    if len(configs) != 1:
        raise ValueError('missing or duplicate configuration')
    config = configs[0]
    for key, value in expected.items():
        if config.get(key) != value:
            raise ValueError(f'configuration differs: {key}')
    if config.get('profile') == PROFILE_NAME:
        check_config(config, config['engine'])
    elif config.get('profile') != 'correctness-fixture' or config['records'] > 100003 or config['cache_bytes'] != 0:
        raise ValueError('fixture configuration cannot qualify a representative measurement')
    if config['engine_timing_instrumentation'] or config['wal'] != 'off':
        raise ValueError('unsupported measurement configuration')
    n = config['records']
    if config.get('driver') != 'snapshot-reads-v4' or config.get('read_measurement') != 'aggregate-closed-loop':
        raise ValueError('aggregate throughput driver required')
    stride = config.get('churn_stride', 1)
    checks = config.get('validation_keys', 0) or n
    validations = [row for row in rows if row['event'] == 'validation']
    names = ['validate-v0', 'validate-v1', 'validate-v2', 'validate-v3', 'validate-reopened']
    if [row['phase'] for row in validations] != names:
        raise ValueError('incomplete ordered model checks')
    for row in validations:
        version = row['version']
        total_live = live_prefix(n, version, n, stride)
        if checks == n:
            live = scanned = total_live
        else:
            positions = (validation_row(i, n, checks) for i in range(checks))
            live = sum(live_prefix(pos + 1, version, n, stride) - live_prefix(pos, version, n, stride)
                       for pos in positions)
            scanned = sum(min(16, total_live - live_prefix(validation_row(i, n, checks), version, n, stride))
                          for i in range(min(checks, 1000)))
        if row.get('scope', 'full') != ('full' if checks == n else 'sampled'):
            raise ValueError('wrong validation scope')
        if row['status'] != 'PASS' or row['point_checks'] != checks or row['live_rows'] != live or row['scan_rows'] != scanned:
            raise ValueError('wrong snapshot model cardinality')
    phases = {row['phase']: row for row in rows if row['event'] == 'phase'}
    wanted = {f'write-v{v}' for v in range(4)} | {f'{op}-v{v}' for v in range(3)
              for op in ('get', 'multiget', 'forward16', 'reverse16')}
    if set(phases) != wanted:
        raise ValueError('missing measured phase')
    for name, row in phases.items():
        if not name.startswith('write'):
            callers = config['read_callers']
            counts = row.get('caller_calls', [])
            if (row.get('read_callers') != callers or len(counts) != callers or
                    sum(counts) != row['calls'] or any(count < 0 for count in counts) or
                    row.get('measurement') != 'aggregate-closed-loop' or
                    row.get('minimum_seconds') != config['read_seconds'] or
                    row['seconds'] < config['read_seconds']):
                raise ValueError('invalid concurrent reader accounting')
        if name.startswith('write'):
            version = int(name[-1])
            calls = n if version == 0 else (n + stride - 1) // stride
            if version == 3:
                first, end = n // 3, n // 3 + max(1, n // 10)
                calls += end - first - ((end + stride - 1) // stride - (first + stride - 1) // stride)
            keys = calls
        elif name.startswith('get'):
            calls, keys = config['queries'], config['queries']
        elif name.startswith('multiget'):
            calls, keys = (config['queries'] + 63) // 64, config['queries']
        else:
            calls = min(config['queries'], 1000)
            version = int(name[-1])
            population = live_prefix(n, version, n, stride)
            keys = sum(min(16, live_prefix(mix(i) % n + 1, version, n, stride)
                           if name.startswith('reverse') else
                           population - live_prefix(mix(i) % n, version, n, stride)) for i in range(calls))
        if not name.startswith('write'):
            minimum_calls = calls
            if row.get('minimum_calls') != minimum_calls:
                raise ValueError('wrong minimum read workload')
            for caller, count in enumerate(counts):
                minimum = max(0, (minimum_calls + callers - 1 - caller) // callers)
                if count < minimum or (not config['read_seconds'] and count != minimum):
                    raise ValueError('reader skipped or duplicated its strided prefix')
            if config['read_seconds']:
                calls = sum(counts)
                if name.startswith('get'):
                    keys = calls
                elif name.startswith('multiget'):
                    # Exactly one initial partial batch, if queries is uneven;
                    # subsequent independent ordinals contain full 64-key batches.
                    keys = calls * 64 - ((64 - config['queries'] % 64) % 64)
                else:
                    # Native checks every returned key/value/order against the
                    # independent model; keep Python's count check bounded.
                    if not 0 <= row['keys'] <= calls * 16:
                        raise ValueError('invalid concurrent scan row count')
                    keys = row['keys']
        if row['calls'] != calls or row['keys'] != keys or row['latency']['count'] != calls or row['seconds'] <= 0:
            raise ValueError('wrong measured operation count')
    resources = [row for row in rows if row['event'] == 'resources']
    if [row['phase'] for row in resources] != ['pinned', 'released', 'reclaimed-candidate', 'reopened']:
        raise ValueError('missing resource samples')
    engine = config.get('engine', 'axiom')
    if engine not in ('axiom', 'rocksdb'):
        raise ValueError('unknown engine')
    error_property = 'reclamation_errors' if engine == 'axiom' else 'background_errors'
    if [row['snapshots'] for row in resources] != [3, 0, 0, 0] or any(row[error_property] for row in resources):
        raise ValueError('snapshot lifetime or reclamation failure')
    complete = [row for row in rows if row['event'] == 'complete']
    if len(complete) != 1 or rows[-1] != complete[0] or complete[0]['status'] != 'PASS':
        raise ValueError('missing final successful close')
    return {'status': 'PASS', 'phases': len(phases), 'model_checks': len(validations), **complete[0]}
