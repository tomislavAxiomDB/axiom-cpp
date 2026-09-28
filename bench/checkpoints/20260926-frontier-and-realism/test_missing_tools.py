#!/usr/bin/env python3
"""Offline mutations: expected absence must not relax any native error check."""
import copy
import json
import pathlib
import sys
import unittest
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE / 'validate_offered.py').exists():
    sys.path.insert(0, str(HERE.parent / '20260926-offered-load'))
import validate_offered as v

FIXTURE = pathlib.Path('/home/ubuntu/axiom-offered-demandwake.20260926.BsQdE1MM')
NATIVE = pathlib.Path('/home/ubuntu/axiom-offered-curves.20260926.hh85prv6/m1.m1-hh85prv6/runs/axiom-on-m1-hh85prv6')


def fixture():
    events = v.native.records(FIXTURE / 'unheld.jsonl')
    events['offered_config'][0].update(version=3, missing_get_percent=100, missing_key_bytes=9,
        missing_key_namespace='append-a5-to-eight-byte-query', value_length_model='constant')
    for kind in ('load_final', 'run_final'):
        for slot in events[kind][0]['slots']:
            count = slot['calls'].get('READ', {}).get('count', 0)
            slot['confirmed_read_misses'] = count
            for label in ('calls', 'logical'):
                if 'READ' in slot[label]: slot[label]['READ_MISS'] = slot[label].pop('READ')
            if count:
                slot['read_value_bytes'] = slot['read_field_name_bytes'] = 0
                slot['supplied_key_bytes'] = 9 * count
    for slot in events['offered_final'][0]['slots']:
        slot['ops']['READ_MISS'] = slot['ops']['READ']
        slot['ops']['READ'] = copy.deepcopy(slot['ops']['SCAN'])  # existing all-zero class
    return events


class MissingGates(unittest.TestCase):
    def check(self, events):
        with mock.patch.object(v.native, 'records', return_value=events):
            return v.check_metrics(pathlib.Path('unused'), 1000, 'C:40,C:40', 1, [1000]*2)

    def test_valid_separate_outcome(self):
        result = self.check(fixture())
        self.assertEqual(sum(p['completed'] for p in result['phases']), 80)
        self.assertEqual(sum(p['calls']['READ_MISS']['count'] for p in result['phases']), 80)

    def test_negative_outcome_mutations(self):
        changes = [
            lambda e: e['offered_config'][0].update(missing_get_percent=0),
            lambda e: e['offered_config'][0].update(missing_get_percent=True),
            lambda e: e['offered_config'][0].update(missing_key_bytes=8),
            lambda e: e['offered_config'][0].update(missing_key_namespace='unknown'),
            lambda e: e['offered_config'][0].update(value_length_model='uniform-mean120'),
            lambda e: e['run_final'][0]['slots'][1].update(confirmed_read_misses=39),
            lambda e: e['run_final'][0]['slots'][1].update(read_value_bytes=120),
            lambda e: e['run_final'][0]['slots'][1].update(read_field_name_bytes=6),
            lambda e: e['run_final'][0]['slots'][1].update(supplied_key_bytes=8*40),
            lambda e: e['run_final'][0]['slots'][1]['calls'].update(READ_FAILED=dict(count=1)),
            lambda e: e['run_final'][0]['slots'][1]['logical']['READ_MISS'].update(count=39),
            lambda e: e['offered_final'][0]['slots'][0]['ops']['READ_MISS'].update(rejected=1),
            lambda e: e['offered_final'][0]['slots'][0]['ops']['READ_MISS']['response'].update(histogram_count=39),
        ]
        for change in changes:
            e = fixture(); change(e)
            with self.assertRaises(ValueError): self.check(e)

    def test_native_notfound_is_exact_and_errors_stay_fatal(self):
        log = (NATIVE / 'run.log').read_text()
        metrics = json.loads((NATIVE / 'summary.json').read_text())
        needle = '[axiom-ycsb-read-failures] not_found=0'
        self.assertEqual(log.count(needle), 1)
        changed = log.replace(needle, '[axiom-ycsb-read-failures] not_found=80')
        v.native.check_native(changed, 'axiom', True, True, metrics, expected_read_misses=80)
        for count in (0, 79, 81, True, -1):
            with self.assertRaises(ValueError):
                v.native.check_native(changed, 'axiom', True, True, metrics, expected_read_misses=count)
        for name in ('get_error', 'decode_error'):
            corrupted = changed.replace(f'{name}=0', f'{name}=1')
            self.assertNotEqual(corrupted, changed)
            with self.assertRaises(ValueError):
                v.native.check_native(corrupted, 'axiom', True, True, metrics, expected_read_misses=80)


if __name__ == '__main__': unittest.main()
