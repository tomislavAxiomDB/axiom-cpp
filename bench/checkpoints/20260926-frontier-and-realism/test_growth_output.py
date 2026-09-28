#!/usr/bin/env python3
import copy
import pathlib
import sys
import test_mixgraph_output as reference
import validate_offered as v


def main(root):
    reference.main(root)
    r = v.check_metrics(root / 'w4.jsonl', 1000, 'M1:100,M1:100,M1:100', 4, [10000]*3)
    assert r['config']['workload_model'] == 'mixgraph-growth-variable'
    assert sum(p['calls'].get('INSERT', {}).get('count', 0) for p in r['phases']) > 0
    for kind in ('key-bytes', 'key-hist', 'producer-key-hist', 'growth-config'):
        config, final, shape = map(copy.deepcopy, (r['config'], r['final'], r['mixgraph_shapes']))
        slot = final['slots'][1]
        if kind == 'key-bytes': slot['supplied_key_bytes'] += 1
        elif kind == 'key-hist': slot['value_sizes']['key_lengths']['17'] = 1
        elif kind == 'producer-key-hist': shape['slots'][0]['accepted_key_lengths']['16'] += 1
        else: config['growth']['insert_percent'] = 0
        try:
            v.check_key_lengths(config, slot, sum(c['count'] for c in slot['calls'].values()))
            v.check_mixgraph(config, final, r['offered_final'], shape)
        except (AssertionError, ValueError):
            pass
        else:
            raise AssertionError('corrupted growth evidence accepted: ' + kind)
    print('PASS growth operation/byte/key conservation and mutation gates')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]))
