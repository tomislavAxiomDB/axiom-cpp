#!/usr/bin/env python3
"""Read-only route-work accounting from completed-load profile counters.

Known complete, interleaved diagnostic lines are removed before parsing. Any
remaining missing/duplicate fields or inconsistent population counts reject the
profile instead of silently turning it into zero work. Coverage is explicit.
These counters measure repeated entries processed, not distinct keys or bytes.
"""
import argparse
import collections
import json
import pathlib
import re

MARKER = '[tiering] in-band-route profile '
KEYS = (
    'output-routes', 'source-routes', 'inserted-routes', 'reused-routes',
    'refreshed-routes', 'fused-routes', 'removed-routes', 'deferred-routes',
    'omitted-routes', 'fill-disk-bytes', 'insert-resident-read',
    'insert-result-written', 'insert-allocated-bytes', 'remove-resident-read',
    'remove-result-written', 'remove-allocated-bytes', 'split-fused-resident',
)
# Each removed event must have its own final field and newline. Never remove
# generic bracketed text, another profile, or an incomplete diagnostic.
INTERLEAVED = re.compile(
    r'\[axiom-phase\] begin_unix_us=\d+[^\n]*? bytes=\d+\n|'
    r'\[axiom-flush-ranges\] subject=\S+[^\n]*? writer_depth_final_min=\d+\n')


def parse_profile(block):
    cleaned = INTERLEAVED.sub('', block)
    end = re.search(r' remove-stream-chunks=\d+(?:\s|$)', cleaned)
    if end is None:
        return None, ['unterminated_profile']
    cleaned = cleaned[:end.end()]
    fields, errors = {}, []
    for key in KEYS:
        matches = re.findall(r'(?<![\w-])' + re.escape(key) + r'=(\d+)(?=\s|$)', cleaned)
        if len(matches) != 1:
            errors.append(key)
        else:
            fields[key] = int(matches[0])
    if errors:
        return None, errors
    if (fields['source-routes'] != fields['inserted-routes'] + fields['reused-routes']
            + fields['deferred-routes']):
        return None, ['source_population_mismatch']
    if fields['output-routes'] != fields['source-routes']:
        return None, ['unique_load_output_population_mismatch']
    if fields['removed-routes'] != fields['inserted-routes']:
        return None, ['source_retirement_mismatch']
    return fields, []


def analyze(root):
    text = (root / 'run.log').read_text().split('\nRun threads:', 1)[0]
    totals, rejected = collections.Counter(), collections.Counter()
    profiles, accepted = text.split(MARKER)[1:], 0
    for block in profiles:
        fields, errors = parse_profile(block)
        if errors:
            rejected.update(errors)
        else:
            accepted += 1
            totals.update(fields)
    return dict(root=str(root), load_complete='Load throughput(ops/sec):' in text,
                emitted_profiles=len(profiles), accepted_profiles=accepted,
                rejected_profiles=len(profiles)-accepted,
                rejection_reasons=dict(rejected), sums_of_accepted_profiles=dict(totals),
                caveats=[
                    'Only complete, internally consistent profiles contribute. '
                    'Rejected work is not zero; totals are partial when coverage is incomplete.',
                    'Counters are repeated entries processed; not distinct keys. '
                    'Only fields ending in bytes are bytes.',
                    'Resident fold output routes can be omitted when reusable unchanged. '
                    'output-routes alone is not the number of data records rewritten.',
                    'Profile completion determines phase assignment. '
                    'These are not on-CPU samples or critical-path seconds.'])


def self_test():
    values = {key: 0 for key in KEYS}
    values.update({'output-routes': 10, 'source-routes': 10,
                   'inserted-routes': 7, 'reused-routes': 3, 'removed-routes': 7})
    block = 'bucket-1 ' + ' '.join(f'{key}={value}' for key, value in values.items())
    block += ' remove-stream-chunks=12\n'
    assert parse_profile(block) == (values, [])
    event = ('[axiom-phase] begin_unix_us=1 end_unix_us=2 '
             'phase=flush.prepare subject=bucket-1 bytes=0\n')
    assert parse_profile(block.replace('source-routes=', 'source-routes=' + event)) == (values, [])
    assert parse_profile(block.replace('source-routes=10', 'source-routes=9'))[0] is None
    assert parse_profile(block.replace('source-routes=10', ''))[0] is None
    assert parse_profile(block + 'unrelated output-routes=999\n') == (values, [])
    print('route-work self-tests PASS')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', type=pathlib.Path, nargs='*')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
    else:
        if not args.roots:
            parser.error('supply at least one run root')
        print(json.dumps([analyze(root) for root in args.roots], indent=2))
