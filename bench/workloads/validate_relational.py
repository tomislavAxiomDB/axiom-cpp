"""Require exact transaction accounting, stored aggregates and clean reopen."""
import argparse
import json
import math
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate(path):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines()]
    require(rows and rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS', 'native completion missing')
    require(not any(row.get('event') == 'failure' for row in rows), 'native failure')
    configs = [row for row in rows if row.get('event') == 'config']; require(len(configs) == 1, 'configuration count')
    config, complete = configs[0], rows[-1]
    require(config['driver'] == 'relational-v1' and config['public_api'] and not config['tpc_c_compliant'], 'workload identity')
    warehouse, district, customer, item, order, line = (config[key] for key in
        ('warehouses', 'districts', 'customers', 'items', 'initial_orders', 'lines'))
    per_warehouse = 1 + item + district * (1 + customer + order * (line + 3))
    records = item + warehouse * per_warehouse
    require(config['records'] == records and config['secondary_index_entries'] == warehouse * district * order, 'physical record count')
    require(config['table_rows'] + config['secondary_index_entries'] == records, 'table/index counts')
    if config['target_records']:
        require(records <= config['target_records'] < records + per_warehouse, 'target scale derivation')
    if config['profile'] == 'validated-production-v1':
        from snapshot_profile import check_config
        check_config(config, config['engine'])
        require(config['writers'] == 16 and config['read_callers'] == 96 and config['phase_seconds'] == 60, 'production caller/duration drift')
    else:
        require(config['profile'] == 'correctness-fixture' and records <= 100003 and config['phase_seconds'] == 0, 'fixture scope')
    phases = [row for row in rows if row.get('event') == 'phase']
    names = ['load', 'new-order', 'payment', 'order-status', 'delivery', 'stock-level']
    require([row['phase'] for row in phases] == names, 'missing/out-of-order transaction phase')
    load = phases[0]
    require(load['calls'] == records and load['records'] == records and load['latency']['count'] == records, 'incomplete load')
    require(sum(load['caller_calls']) == records and load['callers'] == config['writers'], 'load caller accounting')
    for phase in phases:
        seconds = phase['seconds']; require(math.isfinite(seconds) and seconds > 0, 'invalid phase duration')
        require(phase['measurement'] == 'aggregate-closed-loop', 'not aggregate throughput')
        if phase['phase'] == 'load':
            require(math.isclose(phase['calls_s'], records / seconds, rel_tol=1e-9), 'load rate accounting'); continue
        attempts, committed, conflicts = (phase[key] for key in ('attempts', 'committed', 'conflicts'))
        require(committed > 0 and conflicts >= 0 and committed + conflicts == attempts, 'transaction outcome accounting')
        require(attempts >= config['queries'] and seconds >= config['phase_seconds'], 'unfinished phase')
        if config['phase_seconds'] == 0: require(attempts == config['queries'], 'fixture attempt count')
        callers = config['read_callers'] if phase['phase'] in ('order-status', 'stock-level') else config['writers']
        require(phase['callers'] == callers and len(phase['caller_attempts']) == callers and sum(phase['caller_attempts']) == attempts, 'caller coverage')
        require(phase['latency_attempts']['count'] == attempts and phase['latency_committed']['count'] == committed, 'latency coverage')
        require(math.isclose(phase['committed_s'], committed / seconds, rel_tol=1e-9), 'commit rate accounting')
        require(math.isclose(phase['attempts_s'], attempts / seconds, rel_tol=1e-9), 'attempt rate accounting')
        require(0 <= phase['empty_deliveries'] <= committed, 'empty delivery accounting')
    by_name = {phase['phase']: phase for phase in phases}
    require(complete['new_orders'] == by_name['new-order']['committed'] and complete['payments'] == by_name['payment']['committed'], 'commit totals')
    require(complete['delivered_orders'] == by_name['delivery']['committed'] - by_name['delivery']['empty_deliveries'], 'useful delivery count')
    checks = [row for row in rows if row.get('event') == 'validation']
    require([row['stage'] for row in checks] == ['loaded', 'updated', 'reopened'], 'model/reopen coverage')
    count = config['validation_keys'] or records
    require(checks[0]['point_checks'] == count and checks[0]['scanned_records'] == (records if count == records else 0), 'initial coverage')
    for check in checks:
        require(check['status'] == 'PASS', 'validation failure')
        if check['stage'] != 'loaded':
            require(check['allocated_orders'] == complete['new_orders'] and check['payment_cents'] == complete['payment_cents'], 'stored totals differ from commits')
            require(check['relation_samples'] == (config['validation_keys'] or config['queries']), 'relation sample count')
    maintenance = [row for row in rows if row.get('event') == 'maintenance']
    require([row['phase'] for row in maintenance] == ['open', 'load-flush'] + [name + '-flush' for name in names[1:]] + ['close', 'reopen', 'final-close'], 'maintenance coverage')
    require(all(math.isfinite(row['seconds']) and row['seconds'] >= 0 for row in maintenance), 'maintenance duration')
    require(len([row for row in rows if row.get('event') == 'resources']) == 5 and complete['peak_rss_kib'] > 0, 'resource coverage')
    return {'status': 'PASS', 'engine': config['engine'], 'records': records, 'new_orders': complete['new_orders'], 'payments': complete['payments']}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(); parser.add_argument('output'); args = parser.parse_args()
    print(json.dumps(validate(args.output), sort_keys=True))
