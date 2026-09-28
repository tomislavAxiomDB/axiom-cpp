#!/usr/bin/env python3
"""No database writes: exact duration/configuration and lifecycle gates."""
import pathlib
import subprocess
import unittest
import aging_mixgraph as aging


class AgingGates(unittest.TestCase):
    def test_duration_and_templates(self):
        self.assertEqual(aging.SCHEDULE.split(','), ['M1:1200000'] * 6)
        self.assertEqual(sum(int(p.split(':')[1]) for p in aging.SCHEDULE.split(',')), 7200000)
        self.assertEqual(aging.settings.RATES, [100000, 200000, 350000, 500000, 350000, 200000])
        root = pathlib.Path('/home/ubuntu/aging-test.never')
        aging.configure(root)
        inputs = aging.c.inputs
        runners = dict(axiom=inputs.axiom_runner(), rocks=inputs.rocks_runner(root),
                       splinter=inputs.splinter_runner())
        for text in runners.values():
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            for token in ('phase.schedule=' + aging.SCHEDULE, '--schedule ' + aging.SCHEDULE,
                          'offered.workload_model=mixgraph-prefix', '--value-model mixgraph-prefix',
                          'offered.rates=100000,200000,350000,500000,350000,200000',
                          'phase.insert_budget=0', 'fieldlength=43', 'loadthreadcount=16',
                          '--clients 96', 'flock -n 9', 'permission_restore', 'completed-results.sha256'):
                self.assertIn(token, text)
            self.assertNotIn('M1:180000', text)
        self.assertIn('axiom.page_cache_bytes=65536', runners['axiom'])
        self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
        self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
        self.assertIn('rocksdb.cache_size=65536', runners['rocks'])
        self.assertIn('splinterdb.cache_mb=6144', runners['splinter'])
        self.assertIn('permission_restore) == PASS', runners['splinter'])


if __name__ == '__main__':
    unittest.main()
