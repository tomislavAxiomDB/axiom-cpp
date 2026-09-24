#!/usr/bin/env python3
import subprocess
import unittest

from ef_campaign import ARMS, INITIAL, SHA, base, runner_text


class ContinuationTests(unittest.TestCase):
    def test_only_authorized_arms_and_guard_change(self):
        self.assertEqual(ARMS, {'E': 200000000, 'F': 1000000000})
        self.assertEqual(base.ARMS, ARMS)
        self.assertEqual(base.support.ARMS, ARMS)
        self.assertEqual(base.INITIAL, INITIAL)
        self.assertEqual(base.INITIAL_SHA, SHA)
        original = (INITIAL / 'runner.sh').read_text()
        text = runner_text(original)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)
        self.assertEqual(text.replace('[[ $workload == E || $workload == F ]]',
            '[[ $workload == A || $workload == B || $workload == C || $workload == D ]]'), original)
        for expected in ('operations=200000000', 'operations=1000000000',
                         'scans=0.95', 'rmw=0.5', 'recordcount=5000000000',
                         'axiom.page_cache_bytes=65536', 'axiom.page_cache_share_pipeline=true',
                         'axiom.disable_wal=true', 'axiom.trlmap_governor_fpr=0.025',
                         'axiom.memtable_bytes=11960320', 'axiom.memtable_pipeline_budget_bytes=637534208',
                         'fresh-pool-header', 'prior_service_ticks', 'prior_ycsb_ticks',
                         'predecessor-incomplete', 'verify_full_cache.py'):
            self.assertIn(expected, text)

    def test_rejects_changed_or_missing_guard(self):
        with self.assertRaises(RuntimeError):
            runner_text('unrecognized runner')


if __name__ == '__main__':
    unittest.main()
