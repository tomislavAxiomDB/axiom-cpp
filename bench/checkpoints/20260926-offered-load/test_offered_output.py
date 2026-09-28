import json
import pathlib
import sys
from validate_offered import check_size_telemetry, check_value_bytes


def read(root, name):
    events = {}
    for line in (root / (name + '.jsonl')).read_text().splitlines():
        event = json.loads(line)
        events.setdefault(event['event'], []).append(event)
    return events


def check(events):
    config = events['offered_config'][0]
    complete = events['offered_complete'][0]
    final = events['offered_final'][0]
    assert complete['valid'] and not complete['error']
    assert complete['run_us'] >= complete['scheduled_us']
    assert final['queue_size'] == 0 and final['queue_peak'] <= config['queue_capacity']
    native = events['run_final'][0]
    assert native['slots'][0] == events['load_final'][0]['slots'][0]
    for slot in native['slots']:
        check_size_telemetry(config, slot)
    for slot, offered_slot in zip(native['slots'][1:], final['slots']):
        calls = {op: m['count'] for op, m in slot['calls'].items()}
        check_value_bytes(config, slot, calls, offered_slot['ops'])
    offered = completed = rejected = 0
    for slot, phase in zip(final['slots'], config['schedule']):
        n = sum(op['offered'] for op in slot['ops'].values())
        assert n == phase['rate'] * (phase['end_us'] - phase['begin_us']) // 1000000
        for name, op in slot['ops'].items():
            offered += op['offered']; completed += op['completed']; rejected += op['rejected']
            assert op['offered'] == op['accepted'] + op['rejected']
            assert op['accepted'] == op['completed'] and op['cancelled'] == 0
            for metric, count in [('producer_lag', op['offered']), ('queue_wait', op['completed']),
                                  ('execution', op['completed']), ('response', op['completed']),
                                  ('rejection_delay', op['rejected'])]:
                counter = op[metric]
                assert counter['count'] == counter['histogram_count'] == count
                assert sum(counter['latency_log2_us'].values()) == count
                assert counter['histogram_overflow'] == 0
            assert op['response']['latency_ns'] >= op['execution']['latency_ns'] + op['queue_wait']['latency_ns']
            if op['rejected'] == 0:
                assert op['response']['latency_ns'] == (op['producer_lag']['latency_ns'] +
                       op['queue_wait']['latency_ns'] + op['execution']['latency_ns'])
    assert offered == completed + rejected == complete['generated']
    return offered, completed, rejected


root = pathlib.Path(sys.argv[1])
mixed, replay, held, unheld = [read(root, name) for name in ('mixed', 'replay', 'held', 'unheld')]
assert check(mixed) == check(replay) == (3000, 3000, 0)
assert mixed['offered_complete'][0]['offered_stream_hash'] == 15237096986441394943  # qualified constant driver
assert mixed['offered_complete'][0]['offered_stream_hash'] == replay['offered_complete'][0]['offered_stream_hash']
assert check(held) == (80, 5, 75)
assert check(unheld)[0] == 80
assert held['offered_complete'][0]['offered_stream_hash'] == unheld['offered_complete'][0]['offered_stream_hash']
assert held['offered_final'][0]['slots'][0]['ops']['READ']['response']['p99_us'] > 100000
assert not read(root, 'failed')['offered_complete'][0]['valid']
variable_held, variable_unheld = [read(root, name) for name in ('variable-held', 'variable-unheld')]
assert check(variable_held)[0] == check(variable_unheld)[0] == 80
assert check(variable_held)[2] > 0
assert variable_held['offered_complete'][0]['offered_stream_hash'] == \
    variable_unheld['offered_complete'][0]['offered_stream_hash']
rejected_bytes = 0
for slot in variable_held['offered_final'][0]['slots']:
    for op, m in slot['ops'].items():
        assert m['offered_value_bytes'] == m['accepted_value_bytes'] + m['rejected_value_bytes']
        assert m['accepted_value_bytes'] == m['completed_value_bytes']
        rejected_bytes += m['rejected_value_bytes']
assert rejected_bytes > 0
for model, bounds in [('uniform-mean120', (16, 224)), ('long-tail-mean120', (40, 1032))]:
    variable = read(root, model)
    variable_replay = read(root, model + '-replay')
    assert check(variable) == check(variable_replay) == (3000, 3000, 0)
    assert variable['offered_complete'][0]['offered_stream_hash'] == \
        variable_replay['offered_complete'][0]['offered_stream_hash']
    cfg = variable['offered_config'][0]
    assert cfg['value_length_model'] == model and cfg['supplied_value_accounting'] is True
    assert (cfg['min_value_bytes'], cfg['max_value_bytes']) == bounds
    assert cfg['target_mean_value_bytes'] == 120
    for run_slot, offered_slot in zip(variable['run_final'][0]['slots'][1:],
                                     variable['offered_final'][0]['slots']):
        supplied = 0
        for op, m in offered_slot['ops'].items():
            assert m['offered_value_bytes'] == m['accepted_value_bytes'] + m['rejected_value_bytes']
            assert m['accepted_value_bytes'] == m['completed_value_bytes']
            if op in ('READ', 'SCAN'):
                assert m['offered_value_bytes'] == 0
            else:
                assert bounds[0] * m['completed'] <= m['completed_value_bytes'] <= bounds[1] * m['completed']
            supplied += m['completed_value_bytes']
        assert run_slot['write_value_bytes'] == supplied
for percent in (0, 10, 50, 100):
    runs = [read(root, f'missing-{percent}-w{workers}') for workers in (1, 4)]
    assert [check(e) for e in runs] == [(2000, 2000, 0)] * 2
    assert runs[0]['offered_complete'][0]['offered_stream_hash'] == \
        runs[1]['offered_complete'][0]['offered_stream_hash']
    for events in runs:
        assert events['offered_config'][0]['missing_get_percent'] == percent
        for slot, offered in zip(events['run_final'][0]['slots'][1:], events['offered_final'][0]['slots']):
            calls = slot['calls']
            hits = calls.get('READ', {}).get('count', 0)
            misses = calls.get('READ_MISS', {}).get('count', 0)
            assert hits + misses == 1000
            assert misses == slot.get('confirmed_read_misses', 0)
            assert misses == offered['ops'].get('READ_MISS', {}).get('completed', 0)
            assert slot['supplied_key_bytes'] == 8 * hits + 9 * misses
            assert slot['read_value_bytes'] == 120 * hits
            assert slot['read_field_name_bytes'] == 6 * hits
            if percent == 0: assert misses == 0 and 'READ_MISS' not in offered['ops']
            elif percent == 100: assert hits == 0 and misses == 1000
            else: assert percent * 7 < misses < percent * 13
for fault in ('missing-positive', 'hit-negative', 'dirty-negative', 'error-negative'):
    assert not read(root, fault)['offered_complete'][0]['valid']
missing_held, missing_unheld = [read(root, name) for name in ('missing-held', 'missing-unheld')]
assert check(missing_held) == (80, 5, 75)
assert check(missing_unheld) == (80, 80, 0)
assert missing_held['offered_complete'][0]['offered_stream_hash'] == \
    missing_unheld['offered_complete'][0]['offered_stream_hash']
for op in ('READ', 'READ_MISS'):
    assert sum(s['ops'][op]['rejected'] for s in missing_held['offered_final'][0]['slots']) > 0
print('PASS exact arrivals, accepted/rejected/calls, latency decomposition and worker/overload-independent replay')
