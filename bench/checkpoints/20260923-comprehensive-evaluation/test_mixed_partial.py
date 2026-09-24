#!/usr/bin/env python3
import unittest

from mixed_partial import heartbeat_summary


class MixedPartialTests(unittest.TestCase):
    def fixture(self):
        return ['Run threads: 96\n', '2026-09-23 20:00:00 0 sec: 0 operations;\n',
            '[scan-fold-policy] source-tier=1\n',
            '2026-09-23 20:00:01 1 sec: 110 operations; [READ: Count=60 Avg=200 99.9=400] '
            '[UPDATE: Count=30 Avg=2] [INSERT: Count=10 Avg=3] [SCAN: Count=10 Avg=500]\n',
            '[scan-fold-policy] source-tier=2\n',
            '2026-09-23 20:00:02 2 sec: 220 operations; [READ: Count=120 Avg=210] '
            '[UPDATE: Count=60 Avg=2] [INSERT: Count=20 Avg=3] [SCAN: Count=20 Avg=510]\n']

    def test_limits_preserve_estimated_logical_counts_and_call_latency(self):
        for limits in ({'max_seconds': 1}, {'max_estimated_ops': 150},
                       {'before_unix_us': 1790193602000000}):
            with self.subTest(limits=limits):
                result = heartbeat_summary(self.fixture(), **limits)
                self.assertEqual(result['estimated_transactions'], 100)
                self.assertEqual(sum(result['engine_calls'].values()), 110)
                self.assertEqual(result['optional_claims_before_heartbeat'], 1)
                self.assertEqual(result['cumulative_call_latency_us']['READ']['99.9'], 400)
                self.assertIn('Partial', result['caveat'])

    def test_no_workload_and_inconsistent_or_failed_heartbeat_rejected(self):
        with self.assertRaises(ValueError):
            heartbeat_summary(self.fixture()[1:])
        for old, new in (('READ: Count=60', 'READ: Count=61'),
                         ('READ: Count=60', 'READ-FAILED: Count=60')):
            lines = [line.replace(old, new) for line in self.fixture()]
            with self.assertRaises(ValueError):
                heartbeat_summary(lines)

    def test_last_partial_heartbeat_is_not_overwritten_by_final_or_cleanup(self):
        result = heartbeat_summary(self.fixture() + ['Run runtime(sec): 3\n',
            'Run operations(ops): 300\n', '[scan-fold-policy] source-tier=3\n'])
        self.assertEqual(result['estimated_transactions'], 200)
        self.assertEqual(result['optional_claims_before_heartbeat'], 2)


if __name__ == '__main__':
    unittest.main()
