"""Validate sustained mixed outcomes, both intervals, stored totals and reopen."""
import argparse
import json
import math
from pathlib import Path
from validate_relational import require

KINDS = ('new-order', 'payment', 'order-status', 'delivery', 'stock-level')


def validate(path, durable_transactions=False):
    rows = [json.loads(line) for line in Path(path).read_text().splitlines()]
    require(rows and rows[-1].get('event') == 'complete' and rows[-1].get('status') == 'PASS', 'native completion missing')
    require(not any(r.get('event') == 'failure' for r in rows), 'native failure')
    configs = [r for r in rows if r.get('event') == 'config']; require(len(configs) == 1, 'configuration count')
    c, done = configs[0], rows[-1]
    require(c.get('transaction_sync', False) == durable_transactions and
            c['engine_config'].get('transaction_sync', False) == durable_transactions,
            'transaction durability differs from requested validation contract')
    if durable_transactions:
        require(c.get('wal') == 'on' and c['engine_config'].get('wal') == 'on', 'durable commits require WAL')
    require(c['driver'] == 'relational-mixed-v1' and c['public_api'] and not c['tpc_c_compliant'], 'mixed identity')
    w, d, u, i, o, l = (c[k] for k in ('warehouses', 'districts', 'customers', 'items', 'initial_orders', 'lines'))
    per = 1 + i + d * (1 + u + o * (l + 3)); records = i + w * per
    require(c['records'] == records and c['secondary_index_entries'] == w * d * o and
            c['table_rows'] + c['secondary_index_entries'] == records, 'relational scale')
    if c['target_records']: require(records <= c['target_records'] < records + per, 'record target')
    protocol = c['mixed_profile']
    require(protocol['profile'] == 'relational-mixed-v1' and set(protocol['weights']) == set(KINDS) and
            all(isinstance(v, int) and v > 0 for v in protocol['weights'].values()), 'mixed weights')
    require(protocol['sample_seconds'] > 0 and protocol['measurement_seconds'] == c['phase_seconds'], 'mixed duration')
    callers = protocol.get('transaction_callers', c['writers'])
    require(type(callers) is int and callers > 0, 'invalid declared transaction callers')
    require(c['transaction_callers'] == callers, 'transaction pool differs from mixed protocol')
    if c['profile'] == 'validated-production-v1':
        from snapshot_profile import check_config
        check_config(c, c['engine'], durable_transactions=durable_transactions)
        require(c['writers'] == 16 and c['read_callers'] == 96, 'established caller settings changed')
        require(protocol['warmup_seconds'] > 0 and protocol['measurement_seconds'] > 0, 'production interval missing')
    else:
        require(c['profile'] == 'correctness-fixture' and records <= 100003 and c['phase_seconds'] == 0, 'fixture scope')
    phases = [r for r in rows if r.get('event') == 'phase']
    require([r['phase'] for r in phases] == ['load', 'mixed-warmup', 'mixed-measurement'], 'mixed phase coverage')
    load = phases[0]
    require(load['calls'] == records == load['records'] == load['latency']['count'] and
            sum(load['caller_calls']) == records and load['callers'] == c['writers'], 'load coverage')
    for stage, seconds_min in zip(phases[1:], (protocol['warmup_seconds'], protocol['measurement_seconds'])):
        seconds = stage['seconds']; require(math.isfinite(seconds) and seconds > 0 and seconds >= seconds_min, 'interval incomplete')
        require(stage['measurement'] == 'aggregate-closed-loop' and stage['callers'] == c['transaction_callers'], 'aggregate concurrency')
        require(len(stage['caller_attempts']) == stage['callers'] and sum(stage['caller_attempts']) == stage['attempts'], 'caller coverage')
        require(set(stage['by_type']) == set(KINDS), 'type coverage')
        for result in [stage, *stage['by_type'].values()]:
            attempts, commits, conflicts = (result[k] for k in ('attempts', 'committed', 'conflicts'))
            require(attempts > 0 and commits > 0 and commits + conflicts == attempts, 'outcome accounting')
            require(result['latency_attempts']['count'] == attempts and result['latency_committed']['count'] == commits, 'latency coverage')
            require(math.isclose(result['attempts_s'], attempts / seconds, rel_tol=1e-9) and
                    math.isclose(result['committed_s'], commits / seconds, rel_tol=1e-9), 'throughput accounting')
        for field in ('attempts', 'committed', 'conflicts', 'empty_deliveries', 'payment_cents', 'record_reads', 'record_writes_attempted', 'records_scanned'):
            require(sum(r[field] for r in stage['by_type'].values()) == stage[field], 'type totals: ' + field)
        require(stage['attempts'] >= c['queries'], 'minimum work missing')
        if not seconds_min: require(stage['attempts'] == c['queries'], 'fixture work changed')
    require(done['new_orders'] == sum(r['by_type']['new-order']['committed'] for r in phases[1:]) and
            done['payments'] == sum(r['by_type']['payment']['committed'] for r in phases[1:]) and
            done['payment_cents'] == sum(r['payment_cents'] for r in phases[1:]) and
            done['delivered_orders'] == sum(r['by_type']['delivery']['committed'] - r['by_type']['delivery']['empty_deliveries'] for r in phases[1:]), 'warm-up/measurement totals')
    begins = [r for r in rows if r.get('event') == 'mixed-begin']; require(len(begins) == 1, 'continuous start missing')
    b = begins[0]
    require(b['callers'] == c['transaction_callers'], 'mixed start caller count differs')
    require(b['warmup_end_monotonic_ns'] - b['begin_monotonic_ns'] == protocol['warmup_seconds'] * 10**9 and
            b['measurement_end_monotonic_ns'] - b['warmup_end_monotonic_ns'] == protocol['measurement_seconds'] * 10**9, 'clock boundary changed')
    samples = [r for r in rows if r.get('event') == 'mixed-sample']
    require(samples, 'sampling series missing')
    require(all(a['monotonic_ns'] < z['monotonic_ns'] for a, z in zip(samples, samples[1:])), 'nonmonotonic samples')
    for index, stage in enumerate(phases[1:]):
        for kind in KINDS:
            observed = [r['stages'][index][kind] for r in samples]
            for field in ('attempts', 'committed', 'latency_ns'):
                require(all(a[field] <= z[field] for a, z in zip(observed, observed[1:])), 'decreasing live counter')
            require(all(observed[-1][field] == stage['by_type'][kind][field]
                        for field in ('attempts', 'committed')), 'final sampling interval lost')
    if c['profile'] == 'validated-production-v1':
        require(any(r['monotonic_ns'] < b['warmup_end_monotonic_ns'] for r in samples) and
                any(r['monotonic_ns'] >= b['warmup_end_monotonic_ns'] for r in samples), 'warm-up or measurement series discarded')
    checks = [r for r in rows if r.get('event') == 'validation']
    require([r['stage'] for r in checks] == ['loaded', 'updated', 'reopened'] and all(r['status'] == 'PASS' for r in checks), 'model/reopen coverage')
    for check in checks[1:]:
        require(check['allocated_orders'] == done['new_orders'] and check['payment_cents'] == done['payment_cents'], 'stored aggregates')
    if c['profile'] == 'correctness-fixture':
        history = [r for r in rows if r.get('event') == 'history-check']; require(len(history) == 1, 'history uniqueness check missing')
        require(history[0]['histories'] == done['payments'] and history[0]['payment_cents'] == done['payment_cents'], 'history rows lost or reused')
    maintenance = [r['phase'] for r in rows if r.get('event') == 'maintenance']
    require(maintenance == ['open', 'load-flush', 'close', 'reopen', 'final-close'], 'unexpected pause/flush between mixed intervals')
    require(len([r for r in rows if r.get('event') == 'resources']) == 1 and done['peak_rss_kib'] > 0, 'resource coverage')
    return {'status': 'PASS', 'engine': c['engine'], 'records': records,
            'new_orders': done['new_orders'], 'payments': done['payments']}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(); parser.add_argument('output')
    parser.add_argument('--durable-transactions', action='store_true'); args = parser.parse_args()
    print(json.dumps(validate(args.output, args.durable_transactions), sort_keys=True))
