#!/usr/bin/env python3
import subprocess
import unittest

from prepare import runner_text
from verify_workspace import analyze


class Checks(unittest.TestCase):
    def test_same_workload_and_guards(self):
        text = runner_text()
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)
        for token in ('recordcount=5000000000', 'operations=1000000000',
                      'loadthreadcount=16', 'runthreadcount=96',
                      'axiom.memtable_bytes=382730240',
                      'axiom.memtable_pipeline_budget_bytes=20401094656',
                      'axiom.page_cache_bytes=65536', 'axiom.disable_wal=true',
                      'prior_service_ticks', 'prior_ycsb_ticks',
                      'stopped-predecessor-not-verified', 'fresh-pool-header',
                      'sleep 30\nsleep 30', 'verify_workspace.py'):
            self.assertIn(token, text)

    def test_workspace_validator(self):
        config = '[flush-workspace] source=set-reservation fraction=1/1024\n'
        event = ('[axiom-flush-workspace] subject=bucket-0 lanes=4 '
                 'reserved_bytes=4194304 limit_bytes=4718592 '
                 'required_bytes=1100000 input_bytes=3035650400\n')
        self.assertEqual(analyze(config + event)['validation'], 'PASS')
        for bad in (event, config, config + event.replace('lanes=4', 'lanes=0'),
                    config + event.replace('1100000', '9999999'),
                    config + event.replace('limit_bytes=4718592', 'limit_bytes=4718593')):
            with self.assertRaises(ValueError):
                analyze(bad)


if __name__ == '__main__':
    unittest.main(verbosity=2)
