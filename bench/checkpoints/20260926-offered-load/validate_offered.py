#!/usr/bin/env python3
"""Validate open-loop conservation separately from generator/rate qualification."""
import argparse
import json
import math
import pathlib
import sys

# In a frozen campaign this module is adjacent; in the working tree use the
# previously qualified native-setting/error checker without changing it.
if not (pathlib.Path(__file__).parent / 'validate_phases.py').exists():
    sys.path.insert(0, str(pathlib.Path(__file__).parent.parent / '20260925-f-and-transitions'))
import validate_phases as native

OPS = {'READ', 'UPDATE', 'INSERT', 'SCAN', 'READMODIFYWRITE'}
LAG_LIMIT_US = 100  # measurement qualification, not an application latency SLO
GROWTH_KEYS = {16: 32/64, 24: 16/64, 40: 8/64, 72: 4/64, 136: 2/64, 256: 2/64}


def check_key_lengths(config, slot, expected_count, initial=False):
    """Independent native-call key ledger; scan-returned keys are not exposed."""
    require = native.require
    hist = slot.get('value_sizes', {}).get('key_lengths', {})
    require(config.get('key_bytes') is None and isinstance(hist, dict), 'variable-key configuration')
    require(all(str(int(k)) == k and int(k) in GROWTH_KEYS and type(n) is int and n > 0
                for k, n in hist.items()), 'variable-key length/count bounds')
    require(sum(hist.values()) == expected_count and
            sum(int(k) * n for k, n in hist.items()) == slot['supplied_key_bytes'],
            'variable-key exact count/byte conservation')
    if initial:
        for length, mass in GROWTH_KEYS.items():
            require(abs(hist.get(str(length), 0) - expected_count * mass) <=
                    max(50, 7 * math.sqrt(expected_count * mass * (1 - mass))),
                    'initial key distribution sanity')
    return hist


def check_size_telemetry(config, slot):
    """Exact field distributions and bounded per-size native-call latency."""
    require = native.require
    model = config.get('value_length_model', 'constant')
    if model == 'constant':
        require('value_sizes' not in slot, 'unexpected constant-mode size telemetry')
        return None
    alphabet = {'uniform-mean120': set(range(16, 225)),
                'long-tail-mean120': {40, 72, 136, 264, 520, 1032},
                'mixgraph-prefix': set(range(1025))}
    require(model in alphabet, 'unknown size telemetry model')
    memory = config.get('value_size_telemetry_bytes')
    require(type(memory) is int and 0 < memory <= 256 * 1024 * 1024, 'size telemetry memory bound')
    data = slot.get('value_sizes', {})
    fields = data.get('field_lengths', {})
    require(set(fields) == {'returned', 'supplied'}, 'missing field length histograms')
    calls = slot['calls']
    count = lambda op: calls.get(op, {}).get('count', 0)
    summary = {}
    for direction, expected_count, expected_bytes in (
        ('returned', count('READ') + slot['scan_rows'], slot['read_value_bytes']),
        ('supplied', count('INSERT') + count('UPDATE'), slot['write_value_bytes'])):
        hist = fields[direction]
        require(isinstance(hist, dict), 'field histogram is not an object')
        require(all(str(int(k)) == k and int(k) in alphabet[model] and type(n) is int and n > 0
                    for k, n in hist.items()), 'field length/count outside model')
        require(sum(hist.values()) == expected_count and
                sum(int(k) * n for k, n in hist.items()) == expected_bytes, 'field histogram byte/count conservation')
        ordered = sorted((int(k), n) for k, n in hist.items())
        quantiles = {}
        for label, thousandths in (('p50', 500), ('p95', 950), ('p99', 990), ('p999', 999)):
            threshold, cumulative = (expected_count * thousandths + 999) // 1000, 0
            quantiles[label] = None
            for length, n in ordered:
                cumulative += n
                if cumulative >= threshold:
                    quantiles[label] = length
                    break
        summary[direction] = dict(count=expected_count, bytes=expected_bytes,
            mean=expected_bytes / expected_count if expected_count else None,
            min=ordered[0][0] if ordered else None, max=ordered[-1][0] if ordered else None,
            **quantiles)
    upper = (64, 128, 256, 512, 1024, 2048, 8192, 65536, 1048576, 2**64 - 1)
    bands = dict(zip((0,) + upper[:-1], (u - 1 for u in upper)))
    by_op = data.get('native_call_payload_latency', {})
    require(set(by_op) == {'READ', 'INSERT', 'UPDATE', 'SCAN'}, 'native-call size classes')
    totals = {}
    latency_summary = {}
    for op, groups in by_op.items():
        require(isinstance(groups, list), 'size latency groups are not an array')
        used, n_calls, n_bytes, n_ns = set(), 0, 0, 0
        latency_summary[op] = []
        for group in groups:
            low, high = group['min_payload_bytes'], group['max_payload_bytes']
            require(type(low) is int and low in bands and high == bands[low] and low not in used,
                    'invalid/duplicate payload band')
            used.add(low)
            n, b, ns = (group[k] for k in ('count', 'payload_bytes', 'latency_ns'))
            require(type(n) is int and n > 0 and type(b) is int and low * n <= b <= high * n and
                    type(ns) is int and ns >= 0, 'payload band bounds')
            hist = group['latency_log2_us']
            require(all(str(int(k)) == k and 1 <= int(k) < 64 and type(v) is int and v > 0
                        for k, v in hist.items()) and sum(hist.values()) == n,
                    'size latency histogram conservation')
            quantiles = {}
            for label, thousandths in (('p50', 500), ('p95', 950), ('p99', 990), ('p999', 999)):
                threshold, cumulative = (n * thousandths + 999) // 1000, 0
                for bucket, amount in sorted((int(k), v) for k, v in hist.items()):
                    cumulative += amount
                    if cumulative >= threshold:
                        quantiles[label + '_ceil_us_bounds'] = [2**(bucket - 1), 2**bucket - 1]
                        break
            latency_summary[op].append(dict(min_payload_bytes=low, max_payload_bytes=high,
                count=n, mean_us=ns / n / 1000, **quantiles))
            n_calls += n; n_bytes += b; n_ns += ns
        require(n_calls == count(op) and n_ns == calls.get(op, {}).get('latency_ns', 0),
                'size/native call count and duration conservation')
        totals[op] = n_bytes
    require(totals['READ'] + totals['SCAN'] == slot['read_value_bytes'] and
            totals['INSERT'] + totals['UPDATE'] == slot['write_value_bytes'], 'size/native payload conservation')
    summary['native_call_payload_latency'] = latency_summary
    return summary


def check_value_bytes(config, slot, calls, offered):
    """Retain the historical exact-byte gate; opt-in models have extra ledgers."""
    require = native.require
    model = config.get('value_length_model', 'constant')
    records_read = calls.get('READ', 0) + slot['scan_rows']
    records_written = calls.get('UPDATE', 0) + calls.get('INSERT', 0)
    if model == 'constant':
        require(config.get('target_mean_value_bytes', 120) == 120, 'qualified constant field length')
        require(slot['read_value_bytes'] == 120 * records_read and
                slot['write_value_bytes'] == 120 * records_written, 'useful value bytes')
        return
    bounds = {'uniform-mean120': (16, 224), 'long-tail-mean120': (40, 1032), 'mixgraph-prefix': (0, 1024)}
    require(model in bounds, 'unknown variable value model')
    low, high = bounds[model]
    require(config.get('version') in (2, 3) and config.get('supplied_value_accounting') is True and
            config.get('target_mean_value_bytes') == (None if model == 'mixgraph-prefix' else 120) and
            config.get('min_value_bytes') == low and config.get('max_value_bytes') == high,
            'variable value model configuration')
    require(low * records_read <= slot['read_value_bytes'] <= high * records_read,
            'returned variable value bounds')
    total_written = 0
    for op, m in offered.items():
        for stage in ('offered', 'accepted', 'rejected', 'completed'):
            value = m.get(stage + '_value_bytes')
            require(type(value) is int and value >= 0, 'missing/noninteger supplied-value ledger')
            if op in ('UPDATE', 'INSERT', 'READMODIFYWRITE'):
                require(low * m[stage] <= value <= high * m[stage], 'supplied variable value bounds')
            else:
                require(value == 0, 'read/scan supplied a write value')
        require(m['offered_value_bytes'] == m['accepted_value_bytes'] + m['rejected_value_bytes'] and
                m['accepted_value_bytes'] == m['completed_value_bytes'], 'supplied-value conservation')
        total_written += m['completed_value_bytes']
    require(slot['write_value_bytes'] == total_written, 'completed value bytes vs native calls')
    require(low * records_written <= total_written <= high * records_written,
            'completed variable value bounds')


def check_mixgraph(config, final, offered, shape):
    """No relaxed count/error gates: additional model/region/length conservation."""
    require = native.require
    model = config.get('mixgraph', {})
    growth = config.get('workload_model') == 'mixgraph-growth-variable'
    require(config.get('workload_model') in ('mixgraph-prefix', 'mixgraph-growth-variable') and
            config.get('key_bytes') == (None if growth else 48) and
            config.get('initial_value_bytes') == (None if growth else 43) and
            config.get('missing_get_percent', 0) == 0 and config.get('value_length_model') ==
            ('long-tail-mean120' if growth else 'mixgraph-prefix'), 'MixGraph common format')
    if growth:
        require(config.get('growth') == dict(version=1, insert_percent=7, overwrite_percent=7,
            key_length_model='long-tail-coordinate-v1', min_key_bytes=16, max_key_bytes=256,
            mean_key_bytes=35.75, key_lengths=list(GROWTH_KEYS), key_masses_of64=[32,16,8,4,2,2],
            key_encoding='rank-u64be,suffix-u64be,deterministic-padding',
            new_insert_suffix='arrival-id-plus-one', point_domain='initial-only',
            scan_domain='initial-and-completed-inserts', initial_values_variable=True), 'growth recipe')
    require(model.get('model') == 'FAST20-A3-Prefix_dist-adapted' and
            [model.get(k) for k in ('get_percent', 'put_percent', 'seek_percent')] == [83, 14, 3] and
            model.get('range_count') == 30 and model.get('zero_seek_maps_to_scan_one') is True and
            model.get('max_reference_scan_rows') == 9999 and
            model.get('load_order') == 'complete-domain-cycle-walk-permutation', 'MixGraph recipe')
    require(model.get('queried_ranks') == config['recordcount'] // 30 * 30, 'MixGraph key domain')
    weights = model.get('range_weights', [])
    require(len(weights) == 30 and all(type(n) is int and n > 0 for n in weights) and
            sum(weights) == model.get('weight_sum'), 'MixGraph range weights')
    require(type(model.get('telemetry_bytes')) is int and 0 < model['telemetry_bytes'] < 4 * 2**20,
            'MixGraph producer telemetry bound')
    require(len(shape['slots']) == len(offered['slots']), 'MixGraph shape slots')
    initial = final['slots'][0]
    if not growth:
        require(initial['value_sizes']['field_lengths']['supplied'] == {'43': config['recordcount']} and
                initial['write_value_bytes'] == 43 * config['recordcount'], 'MixGraph initial payload')
    names = ('READ', 'UPDATE', 'SCAN', 'INSERT') if growth else ('READ', 'UPDATE', 'SCAN')
    for s, o, h in zip(final['slots'][1:], offered['slots'], shape['slots']):
        require(s['slot'] == o['slot'] == h['slot'], 'MixGraph shape attribution')
        require(set(s['logical']) <= set(names) and (growth or o['ops']['INSERT']['offered'] == 0) and
                o['ops']['READMODIFYWRITE']['offered'] == 0, 'MixGraph added writes/RMW')
        regions = h['ranges']
        require(len(regions) == 30 and [r['range'] for r in regions] == list(range(30)), 'MixGraph regions')
        for r in regions:
            require(set(r['ops']) == set(names), 'MixGraph region operation names')
            for counts in r['ops'].values():
                require(set(counts) == {'offered', 'accepted', 'rejected'} and
                        all(type(v) is int and v >= 0 for v in counts.values()) and
                        counts['offered'] == counts['accepted'] + counts['rejected'], 'MixGraph region counts')
        for op in names:
            for stage in ('offered', 'accepted', 'rejected'):
                require(sum(r['ops'][op][stage] for r in regions) == o['ops'][op][stage],
                        'MixGraph region/op ledger mismatch')
        for kind, op, low, high in (('value', 'UPDATE', 40 if growth else 0, 1032 if growth else 1024), ('scan', 'SCAN', 1, 9999)):
            writing_ops = ('UPDATE', 'INSERT') if growth and kind == 'value' else (op,)
            for stage in ('offered', 'accepted'):
                hist = h[stage + '_' + kind + '_lengths']
                require(all(str(int(k)) == k and low <= int(k) <= high and type(v) is int and v > 0
                            for k, v in hist.items()) and sum(hist.values()) == sum(o['ops'][name][stage] for name in writing_ops),
                        'MixGraph offered/accepted length distribution')
                total = sum(int(k) * v for k, v in hist.items())
                if kind == 'value': require(total == sum(o['ops'][name][stage + '_value_bytes'] for name in writing_ops), 'MixGraph supplied bytes')
                elif stage == 'accepted': require(total == s['scan_requested_rows'], 'MixGraph requested scan rows')
            offered_hist, accepted_hist = h['offered_' + kind + '_lengths'], h['accepted_' + kind + '_lengths']
            require(all(v <= offered_hist.get(k, 0) for k, v in accepted_hist.items()), 'MixGraph admission histogram')
        require(s['value_sizes']['field_lengths']['supplied'] == h['accepted_value_lengths'],
                'MixGraph successful update lengths differ from admitted requests')
        if growth:
            for stage in ('offered', 'accepted'):
                keys = h[stage + '_key_lengths']
                require(all(str(int(k)) == k and int(k) in GROWTH_KEYS and type(n) is int and n > 0
                            for k, n in keys.items()) and
                        sum(keys.values()) == sum(o['ops'][name][stage] for name in names), 'producer key counts')
            require(h['accepted_key_lengths'] == s['value_sizes']['key_lengths'] and
                    all(n <= h['offered_key_lengths'].get(k, 0) for k, n in h['accepted_key_lengths'].items()),
                    'producer/native key histogram mismatch')
        require(0 <= h['accepted_corrected_zero_scans'] <= h['corrected_zero_scans'] <=
                h['offered_scan_lengths'].get('1', 0) and h['accepted_corrected_zero_scans'] <=
                h['accepted_scan_lengths'].get('1', 0), 'MixGraph zero-Seek correction')
        # Exact83/14/3 input buckets apply when the population is a multiple of1000.
        if config['recordcount'] % 1000 == 0:
            n = sum(o['ops'][op]['offered'] for op in names)
            for op, p in zip(names, (.83, .07, .03, .07) if growth else (.83, .14, .03)):
                require(abs(o['ops'][op]['offered'] - n*p) <= max(50, 7*math.sqrt(n*p*(1-p))),
                        'MixGraph operation distribution')


def check_metrics(path, expected_records, expected_schedule, clients, rates=None):
    events = native.records(path)
    def one(name):
        native.require(len(events[name]) == 1, 'missing/duplicate ' + name)
        return events[name][0]
    config, load, final, offered, complete = map(one, ('offered_config', 'load_final', 'run_final',
                                                     'offered_final', 'offered_complete'))
    one('prepare_for_run')
    epoch = one('run_epoch')
    require = native.require
    growth = config.get('workload_model') == 'mixgraph-growth-variable'
    mixgraph = config.get('workload_model', 'ycsb') == 'mixgraph-prefix' or growth
    require(config.get('workload_model', 'ycsb') in ('ycsb', 'mixgraph-prefix', 'mixgraph-growth-variable'), 'unknown workload model')
    require((config.get('value_length_model') == 'mixgraph-prefix') == (mixgraph and not growth), 'model/size-policy mismatch')
    key_bytes = 48 if mixgraph else 8
    missing_percent = config.get('missing_get_percent', 0)
    require(type(missing_percent) is int and missing_percent in (0, 10, 50, 100), 'missing percentage')
    allowed_ops = OPS | {'READ_MISS'} if missing_percent else OPS
    if missing_percent:
        require(config.get('version') == 3 and config.get('missing_key_bytes') == 9 and
                config.get('missing_key_namespace') == 'append-a5-to-eight-byte-query' and
                config.get('value_length_model') == 'constant', 'missing query configuration')
    require(complete['valid'] is True and not complete['error'], 'native offered validity')
    require(config['recordcount'] == expected_records and config['run_clients'] == clients, 'records/clients')
    require(config['key_domain'] == 'initial', 'key domain')
    require(config['arrival_model'] in ('poisson', 'periodic'), 'arrival model')
    schedule = config['schedule']
    require(not missing_percent or all(p['name'] == 'C' for p in schedule), 'missing slice must be read-only')
    require(','.join(f"{p['name']}:{(p['end_us']-p['begin_us'])//1000}" for p in schedule) ==
            expected_schedule, 'schedule mismatch')
    if rates is not None:
        require([p['rate'] for p in schedule] == rates, 'offered rate grid')
    cursor = 0
    for i, p in enumerate(schedule, 1):
        require(p['slot'] == i and p['begin_us'] == cursor and p['end_us'] > cursor, 'phase boundaries')
        cursor = p['end_us']
    require(complete['scheduled_us'] == cursor and complete['run_us'] >= cursor, 'incomplete offered horizon')
    require(len(final['slots']) == len(schedule) + 1 and len(offered['slots']) == len(schedule), 'slots')
    require(offered['queue_size'] == 0 and 0 <= offered['queue_peak'] <= config['queue_capacity'], 'queue bound/drain')
    require(final['slots'][0] == load['slots'][0], 'load changed during workload')
    require(set(load['slots'][0]['calls']) == {'INSERT'} and
            load['slots'][0]['calls']['INSERT']['count'] == expected_records, 'exact load')
    def counter(c, count=None, interval=False):
        require(c['count'] == c['histogram_count'] and c['histogram_overflow'] == 0, 'histogram conservation')
        if count is not None:
            require(c['count'] == count, 'latency sample count')
        if interval:
            require(sum(c['latency_log2_us'].values()) == c['count'], 'interval sample count')
        percentiles = [c[k] for k in ('p50_us', 'p95_us', 'p99_us', 'p999_us')]
        require(all(math.isfinite(v) and v >= 0 for v in percentiles) and percentiles == sorted(percentiles),
                'latency order')
    for s in final['slots']:
        for kind in ('calls', 'logical'):
            require(set(s[kind]) <= allowed_ops, 'failed/unsupported operation')
            for c in s[kind].values():
                counter(c, interval=kind == 'logical')
        require(0 <= s['scan_rows'] <= s['scan_requested_rows'], 'scan rows')
        require(s.get('confirmed_read_misses', 0) == s['calls'].get('READ_MISS', {}).get('count', 0),
                'confirmed vs timed native missing Gets')
        if missing_percent: require('confirmed_read_misses' in s, 'missing outcome confirmation')
        check_size_telemetry(config, s)
    if config.get('value_length_model', 'constant') != 'constant':
        initial = load['slots'][0]
        if growth: check_key_lengths(config, initial, expected_records, initial=True)
        require((growth or initial['supplied_key_bytes'] == key_bytes * expected_records) and
                initial['write_field_name_bytes'] == 6 * expected_records and
                initial['read_value_bytes'] == 0, 'variable load key/name accounting')
        hist = initial['value_sizes']['field_lengths']['supplied']
        probability = ({43: 1.0} if mixgraph and not growth else {n: 1 / 209 for n in range(16, 225)}
                       if config['value_length_model'] == 'uniform-mean120' else
                       {40: 32/64, 72: 16/64, 136: 8/64, 264: 4/64, 520: 2/64, 1032: 2/64})
        for length, mass in probability.items():
            require(abs(hist.get(str(length), 0) - expected_records * mass) <=
                    max(50, 7 * math.sqrt(expected_records * mass * (1 - mass))),
                    'variable load distribution sanity')
    generated = 0
    phases = []
    for p, s, o in zip(schedule, final['slots'][1:], offered['slots']):
        require(p['slot'] == s['slot'] == o['slot'] and set(o['ops']) == allowed_ops, 'offered phase attribution')
        logical = {op: c['count'] for op, c in s['logical'].items()}
        calls = {op: c['count'] for op, c in s['calls'].items()}
        phase_ops = ({'READ', 'UPDATE', 'SCAN', 'INSERT'} if growth else {'READ', 'UPDATE', 'SCAN'} if mixgraph else set(native.ALLOWED[p['name']])) | \
                    ({'READ_MISS'} if missing_percent else set())
        require(set(logical) <= phase_ops, 'wrong phase operation')
        rmw = logical.get('READMODIFYWRITE', 0)
        expected = {op: logical.get(op, 0) + (rmw if op in ('READ', 'UPDATE') else 0)
                    for op in ('READ', 'UPDATE', 'INSERT', 'SCAN')}
        if missing_percent: expected['READ_MISS'] = logical.get('READ_MISS', 0)
        require(calls == {op: n for op, n in expected.items() if n}, 'logical/call accounting')
        n_offered = n_done = n_rejected = lag = 0
        for op, m in o['ops'].items():
            require(all(type(m[k]) is int and m[k] >= 0 for k in
                        ('offered', 'accepted', 'rejected', 'completed', 'cancelled')), 'negative count')
            require(m['offered'] == m['accepted'] + m['rejected'] and
                    m['accepted'] == m['completed'] and m['cancelled'] == 0, 'arrival conservation')
            require(m['completed'] == logical.get(op, 0), 'completed logical count')
            require(op in phase_ops or m['offered'] == 0, 'offered operation class')
            for metric, count in [('producer_lag', m['offered']), ('queue_wait', m['completed']),
                                  ('execution', m['completed']), ('response', m['completed']),
                                  ('rejection_delay', m['rejected'])]:
                counter(m[metric], count, True)
            remainder = m['response']['latency_ns'] - m['execution']['latency_ns'] - m['queue_wait']['latency_ns']
            require(0 <= remainder <= m['producer_lag']['latency_ns'], 'latency decomposition')
            if not m['rejected']:
                require(remainder == m['producer_lag']['latency_ns'], 'exact latency decomposition')
            n_offered += m['offered']; n_done += m['completed']; n_rejected += m['rejected']
            if m['offered']:
                lag = max(lag, m['producer_lag']['p99_us'])
        seconds = (p['end_us'] - p['begin_us']) / 1e6
        expected_n = seconds * p['rate']
        if config['arrival_model'] == 'periodic':
            require(n_offered == math.ceil(expected_n), 'periodic offered count')
        else:
            require(abs(n_offered - expected_n) <= max(50, 7 * math.sqrt(expected_n)), 'Poisson count sanity')
        require(0 <= s['late_completions'] <= n_done, 'late completion accounting')
        check_value_bytes(config, s, calls, o['ops'])
        require(s['read_field_name_bytes'] == 6 * (calls.get('READ', 0) + s['scan_rows']) and
                s['write_field_name_bytes'] == 6 * (calls.get('UPDATE', 0) + calls.get('INSERT', 0)),
                'field name bytes')
        if growth: check_key_lengths(config, s, sum(calls.values()))
        else: require(s['supplied_key_bytes'] == key_bytes * sum(calls.values()) + calls.get('READ_MISS', 0), 'key bytes')
        if missing_percent:
            q = missing_percent / 100
            tolerance = 0 if missing_percent == 100 else max(50, 7 * math.sqrt(n_offered * q * (1-q)))
            require(abs(o['ops']['READ_MISS']['offered'] - n_offered * q) <= tolerance,
                    'offered missing fraction sanity')
        generated += n_offered
        phases.append(dict(slot=p['slot'], name=p['name'], seconds=seconds, target_rate=p['rate'],
             offered=n_offered, completed=n_done, rejected=n_rejected, rejection_fraction=n_rejected / max(1, n_offered),
             completed_by_phase_deadline=n_done - s['late_completions'],
             within_deadline_tx_s=(n_done-s['late_completions']) / seconds,
             producer_p99_us=lag, generator_qualified=lag <= LAG_LIMIT_US,
             tail_us=max(0, s['completion_us_max']-p['end_us']),
             scan_rows=s['scan_rows'], logical=s['logical'], calls=s['calls'], offered_metrics=o['ops'],
             value_sizes=check_size_telemetry(config, s)))
    require(generated == complete['generated'], 'total offered count')
    shapes = one('mixgraph_final') if mixgraph else None
    if mixgraph: check_mixgraph(config, final, offered, shapes)
    return dict(config=config, load=load, final=final, offered_final=offered, complete=complete,
                epoch=epoch, phases=phases, generator_lag_limit_us=LAG_LIMIT_US,
                load_inserts_s=expected_records * 1e6 / complete['load_us'],
                load_value_sizes=check_size_telemetry(config, load['slots'][0]), mixgraph_shapes=shapes)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    p.add_argument('--engine', choices=('axiom', 'rocks', 'splinter'), required=True)
    p.add_argument('--records', type=int, required=True)
    p.add_argument('--clients', type=int, required=True)
    p.add_argument('--schedule', required=True)
    p.add_argument('--rates', required=True)
    p.add_argument('--sharing', action='store_true')
    p.add_argument('--cache-bytes', type=int)
    p.add_argument('--cache-shard-bits', type=int)
    p.add_argument('--splinter-disk-bytes', type=int)
    p.add_argument('--value-model', choices=('constant', 'uniform-mean120', 'long-tail-mean120', 'mixgraph-prefix'),
                   default='constant')
    p.add_argument('--missing-get-percent', type=int, choices=(0, 10, 50, 100), default=0)
    p.add_argument('--workload-model', choices=('ycsb', 'mixgraph-prefix', 'mixgraph-growth-variable'))
    a = p.parse_args()
    r = check_metrics(a.root / 'phases.jsonl', a.records, a.schedule, a.clients, list(map(int, a.rates.split(','))))
    if a.workload_model: native.require(r['config'].get('workload_model') == a.workload_model, 'requested workload model mismatch')
    native.require(r['config'].get('value_length_model', 'constant') == a.value_model,
                   'requested value model mismatch')
    native.require(r['config'].get('missing_get_percent', 0) == a.missing_get_percent,
                   'requested missing percentage mismatch')
    log = (a.root / 'run.log').read_text()
    native.require('OFFERED_DRIVER_ERROR' not in log, 'offered driver error')
    r['native'] = native.check_native(log, a.engine, a.records == 5000000000, a.sharing, r,
        cache_bytes=a.cache_bytes, cache_shard_bits=a.cache_shard_bits,
        splinter_disk_bytes=a.splinter_disk_bytes,
        expected_read_misses=sum(p['calls'].get('READ_MISS', {}).get('count', 0) for p in r['phases']))
    if a.records == 5000000000:
        sys.path.insert(0, str(a.root))
        from static_validate import check_telemetry
        r['whole_process_resources'] = check_telemetry(a.root)
    r['validation'] = 'PASS'
    print(json.dumps(r, indent=2))
