#!/usr/bin/env python3
"""Check the directed fake-DB trials' exact final accounting (after writers join)."""
import json
import pathlib
import sys


def read(path):
    records = [json.loads(line) for line in path.read_text().splitlines()]
    return {x['event']: x for x in records}


def validate_final(final):
    for slot in final['slots']:
        for kind in ('calls', 'logical'):
            for counter in slot[kind].values():
                assert counter['histogram_count'] == counter['count']
                assert counter['histogram_overflow'] == 0
                if kind == 'logical':
                    assert sum(counter['latency_log2_us'].values()) == counter['count']
                assert counter['p50_us'] <= counter['p95_us'] <= counter['p99_us'] <= counter['p999_us']
        calls = slot['calls']
        n = lambda op: calls.get(op, {}).get('count', 0)
        assert slot['read_value_bytes'] == 8 * (n('READ') + slot['scan_rows'])
        assert slot['write_value_bytes'] == 8 * (n('INSERT') + n('UPDATE'))
        assert slot['scan_rows'] <= slot['scan_requested_rows']


def main(root):
    assert not (root / 'invalid.jsonl').exists()
    locality = read(root / 'locality.jsonl')
    validate_final(locality['run_final'])
    assert locality['complete']['valid'] and locality['complete']['acknowledged_last_key'] == 999
    assert locality['config']['locality'] == 'zipfian-mirror'
    assert locality['config']['locality_theta'] == '0.8'
    assert locality['config']['locality_directions'] == 'forward,reverse,forward'
    assert locality['config']['insert_budget'] == 0
    for slot in locality['run_final']['slots'][1:]:
        assert set(slot['logical']) == set(slot['calls']) == {'READ'}
    held = read(root / 'held.jsonl')
    validate_final(held['run_final'])
    assert held['complete']['valid'] and held['complete']['call_counts_match']
    assert len(held['config']['schedule']) == 5
    assert held['run_final']['slots'][1]['late_completions'] >= 1
    assert set(held['run_final']['slots'][1]['logical']) == {'READ'}
    assert set(held['run_final']['slots'][5]['logical']) == {'READ'}
    assert not read(root / 'failed.jsonl')['complete']['valid']
    tail = read(root / 'tail.jsonl')
    validate_final(tail['run_final'])
    assert tail['complete']['valid']
    assert tail['complete']['run_us'] > tail['complete']['scheduled_us']
    assert tail['run_final']['slots'][1]['late_completions'] >= 1
    print('PASS exact accounting, histogram counts, useful bytes, phase ownership, error and tail outcomes')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]))
