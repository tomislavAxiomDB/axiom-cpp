#!/usr/bin/env python3
import subprocess
import unittest

from prepare import MEMTABLE, PIPELINE, runner_text
from verify_workspace import analyze


class Checks(unittest.TestCase):
    def test_same_workload_scaled_both_budgets_and_preserved_guards(self):
        text = runner_text()
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)
        self.assertEqual(MEMTABLE, 11960320 * 64)
        self.assertEqual(PIPELINE, 637534208 * 64)
        for token in ('recordcount=5000000000', 'operations=1000000000',
                      'loadthreadcount=16', 'runthreadcount=96',
                      'axiom.memtable_bytes=765460480',
                      'axiom.memtable_pipeline_budget_bytes=40802189312',
                      '--axiom-memtable-bytes 765460480',
                      '--axiom-memtable-pipeline-budget-bytes 40802189312',
                      'axiom.page_cache_bytes=65536', 'axiom.disable_wal=true',
                      'prior_service_ticks', 'prior_ycsb_ticks',
                      'predecessor-incomplete', 'fresh-pool-header',
                      'sleep 30\nsleep 30', 'verify_workspace.py',
                      'axiom-ycsb-postload-flush-workspace-64x-*.service'):
            self.assertIn(token, text)
        self.assertNotIn('382730240', text)
        self.assertNotIn('20401094656', text)

    def test_workspace_validator(self):
        config = '[flush-workspace] source=set-reservation fraction=1/1024\n'
        event = ('[axiom-flush-workspace] subject=bucket-0 lanes=4 '
                 'reserved_bytes=8388608 limit_bytes=8912896 '
                 'required_bytes=4400000 input_bytes=12142601600\n')
        self.assertEqual(analyze(config + event)['validation'], 'PASS')
        for bad in (event, config, config + event.replace('lanes=4', 'lanes=0'),
                    config + event.replace('4400000', '9999999'),
                    config + event.replace('limit_bytes=8912896', 'limit_bytes=8912897')):
            with self.assertRaises(ValueError):
                analyze(bad)


if __name__ == '__main__':
    unittest.main(verbosity=2)
