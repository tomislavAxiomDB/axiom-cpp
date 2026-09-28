#!/usr/bin/env python3
"""Offline mutations for future variable-value byte ledgers; no native trial."""
import copy
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / '20260926-offered-load'))
from validate_offered import check_value_bytes, check_size_telemetry


class VariableBytes(unittest.TestCase):
    def fixture(self):
        cfg = dict(version=2, value_length_model='uniform-mean120', target_mean_value_bytes=120,
                   min_value_bytes=16, max_value_bytes=224, supplied_value_accounting=True)
        slot = dict(scan_rows=3, read_value_bytes=400, write_value_bytes=144)
        calls = dict(READ=2, UPDATE=2, INSERT=0, SCAN=1)
        ops = {}
        for op in ('READ', 'SCAN', 'UPDATE', 'INSERT', 'READMODIFYWRITE'):
            ops[op] = dict(offered=0, accepted=0, rejected=0, completed=0,
                           offered_value_bytes=0, accepted_value_bytes=0,
                           rejected_value_bytes=0, completed_value_bytes=0)
        ops['UPDATE'].update(offered=3, accepted=2, rejected=1, completed=2,
                             offered_value_bytes=368, accepted_value_bytes=144,
                             rejected_value_bytes=224, completed_value_bytes=144)
        return cfg, slot, calls, ops

    def test_conservation_and_exact_native_write_total(self):
        cfg, slot, calls, ops = self.fixture()
        check_value_bytes(cfg, slot, calls, ops)
        for key, bad in (('offered_value_bytes', 367), ('completed_value_bytes', 143),
                         ('rejected_value_bytes', 225), ('accepted_value_bytes', True)):
            changed = copy.deepcopy(ops)
            changed['UPDATE'][key] = bad
            with self.assertRaises(ValueError):
                check_value_bytes(cfg, slot, calls, changed)
        with self.assertRaisesRegex(ValueError, 'native calls'):
            check_value_bytes(cfg, dict(slot, write_value_bytes=145), calls, ops)
        with self.assertRaisesRegex(ValueError, 'returned variable value bounds'):
            check_value_bytes(cfg, dict(slot, read_value_bytes=1), calls, ops)
        with self.assertRaises(ValueError):
            check_value_bytes(dict(cfg, min_value_bytes=0), slot, calls, ops)

    def test_constant_gate_remains_exact(self):
        slot = dict(scan_rows=3, read_value_bytes=600, write_value_bytes=240)
        calls = dict(READ=2, UPDATE=2)
        check_value_bytes({}, slot, calls, {})
        with self.assertRaisesRegex(ValueError, 'useful value bytes'):
            check_value_bytes({}, dict(slot, write_value_bytes=239), calls, {})
        with self.assertRaises(ValueError):
            check_value_bytes(dict(value_length_model='unknown'), slot, calls, {})

    def telemetry(self):
        cfg, slot, _, _ = self.fixture()
        cfg['value_size_telemetry_bytes'] = 50000
        slot['calls'] = dict(READ=dict(count=2, latency_ns=2000),
                             SCAN=dict(count=1, latency_ns=3000), UPDATE=dict(count=2, latency_ns=4000))
        def band(low, high, count, payload, ns, bucket):
            return dict(min_payload_bytes=low, max_payload_bytes=high, count=count,
                        payload_bytes=payload, latency_ns=ns, latency_log2_us={str(bucket): count})
        slot['value_sizes'] = dict(field_lengths=dict(
            returned={'16': 1, '40': 1, '64': 1, '80': 1, '200': 1}, supplied={'64': 1, '80': 1}),
            native_call_payload_latency=dict(
                INSERT=[], READ=[band(0, 63, 1, 40, 1000, 1), band(128, 255, 1, 200, 1000, 1)],
                SCAN=[band(128, 255, 1, 160, 3000, 2)], UPDATE=[band(64, 127, 2, 144, 4000, 2)]))
        return cfg, slot

    def test_size_summary_and_mutations(self):
        cfg, slot = self.telemetry()
        summary = check_size_telemetry(cfg, slot)
        self.assertEqual(summary['returned']['mean'], 80)
        self.assertEqual(summary['supplied']['p99'], 80)
        self.assertEqual(summary['native_call_payload_latency']['SCAN'][0]['p99_ceil_us_bounds'], [2, 3])
        mutations = [
            lambda x: x['value_sizes']['field_lengths']['returned'].update({'17': 1}),
            lambda x: x['value_sizes']['field_lengths']['supplied'].update({'64': True}),
            lambda x: x['value_sizes']['native_call_payload_latency']['READ'][0].update(latency_ns=999),
            lambda x: x['value_sizes']['native_call_payload_latency']['SCAN'][0].update(payload_bytes=159),
            lambda x: x['value_sizes']['native_call_payload_latency']['SCAN'][0]['latency_log2_us'].update({'2': 2}),
            lambda x: x['value_sizes']['native_call_payload_latency']['UPDATE'].append(
                x['value_sizes']['native_call_payload_latency']['UPDATE'][0]),
        ]
        for mutate in mutations:
            changed = copy.deepcopy(slot)
            mutate(changed)
            with self.assertRaises(ValueError):
                check_size_telemetry(cfg, changed)
        with self.assertRaises(ValueError):
            check_size_telemetry(dict(cfg, value_size_telemetry_bytes=300*1024*1024), slot)
        with self.assertRaises(ValueError):
            check_size_telemetry({}, slot)


if __name__ == '__main__':
    unittest.main()
