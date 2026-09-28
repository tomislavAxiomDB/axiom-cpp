#!/usr/bin/env python3
"""Run against directed output AFTER compiled driver tests finish."""
import copy
import json
import pathlib
import sys

import validate_offered as v


def main(root):
    reports = {}
    for name in ('w4', 'w1', 'held', 'unheld'):
        held = name in ('held', 'unheld')
        reports[name] = v.check_metrics(root / (name + '.jsonl'), 1000,
            'M1:40,M1:40' if held else 'M1:100,M1:100,M1:100',
            4 if name == 'w4' else 1, [1000, 1000] if held else [10000]*3)
    assert reports['w4']['complete']['offered_stream_hash'] == reports['w1']['complete']['offered_stream_hash']
    assert reports['held']['complete']['offered_stream_hash'] == reports['unheld']['complete']['offered_stream_hash']
    assert sum(p['rejected'] for p in reports['held']['phases']) > 0
    assert max(p['tail_us'] for p in reports['held']['phases']) > 0
    source = reports['w4']
    mutations = []
    wrong = copy.deepcopy(source['mixgraph_shapes']); wrong['slots'][0]['ranges'][0]['ops']['READ']['offered'] += 1
    mutations.append((source['config'], source['final'], source['offered_final'], wrong))
    wrong = copy.deepcopy(source['mixgraph_shapes']); wrong['slots'][0]['accepted_scan_lengths']['0'] = 1
    mutations.append((source['config'], source['final'], source['offered_final'], wrong))
    wrong = copy.deepcopy(source['config']); wrong['key_bytes'] = 8
    mutations.append((wrong, source['final'], source['offered_final'], source['mixgraph_shapes']))
    wrong = copy.deepcopy(source['config']); wrong['mixgraph']['put_percent'] = 20
    mutations.append((wrong, source['final'], source['offered_final'], source['mixgraph_shapes']))
    for args in mutations:
        try:
            v.check_mixgraph(*args)
        except (AssertionError, ValueError):
            pass
        else:
            raise AssertionError('corrupted MixGraph evidence accepted')
    print('PASS MixGraph replay, rejection/drain accounting and four evidence mutation checks')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]))
