#!/usr/bin/env python3
"""Offline scan-frontier runner/qualification/lifecycle guards only."""
import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock
import scan_frontier as study


class ScanFrontier(unittest.TestCase):
    def test_three_memory_points_preserve_e_shape(self):
        root = pathlib.Path('/home/ubuntu/scan-frontier-test.never')
        for point, capacities in study.CAPACITIES.items():
            study.configure(root, point)
            runners = {'axiom': study.c.inputs.axiom_runner(), 'rocks': study.c.inputs.rocks_runner(root),
                       'splinter': study.c.inputs.splinter_runner()}
            for engine, text in runners.items():
                subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                self.assertIn('-p phase.schedule=' + ','.join(['E:180000'] * 5), text)
                self.assertIn('-p offered.rates=25000,50000,100000,150000,200000', text)
                self.assertIn('--cache-bytes ' + str(capacities[engine]), text)
                self.assertIn('flock -n 9', text)
                self.assertIn('loadthreadcount=16', text)
                self.assertIn('--clients 96', text)
                self.assertNotIn('offered.value_lengths', text)
                self.assertIn('permission_restore', text)
            bits = 0 if point == 'baseline' else 6
            self.assertIn('rocksdb.cache_shard_bits=' + str(bits), runners['rocks'])
            self.assertIn('--cache-shard-bits ' + str(bits), runners['rocks'])
            self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
            self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
            self.assertIn('splinterdb.memtable_mb=192', runners['splinter'])

    def test_qualification_uses_small_e_and_fresh_paths(self):
        root, scratch = pathlib.Path('/home/ubuntu/scan-qual.never'), pathlib.Path('/mnt/nvme1/scan-qual.never')
        for engine in ('axiom', 'rocks', 'splinter'):
            dest, props = study.qualification_config(root, scratch, engine)
            self.assertEqual(props['recordcount'], '10000000')
            self.assertEqual(props['phase.schedule'], study.QUAL_SCHEDULE)
            self.assertEqual(props['offered.rates'], '500,2000,500')
            self.assertEqual(props['loadthreadcount'], '16')
            self.assertEqual(props['runthreadcount'], '96')
            self.assertEqual(props['phase.output'], str(dest / 'phases.jsonl'))
            key = {'axiom': 'axiom.dbpath', 'rocks': 'rocksdb.dbname', 'splinter': 'splinterdb.dbpath'}[engine]
            self.assertTrue(props[key].startswith(str(scratch) + '/'))
            if engine == 'rocks': self.assertEqual(props['rocksdb.cache_shard_bits'], '0')

    def test_predecessor_blocks_native_activity(self):
        with tempfile.TemporaryDirectory(prefix='scan-predecessor-test.') as directory:
            root = pathlib.Path(directory)
            (root / 'status.json').write_text(json.dumps(dict(state='RUNNING')))
            with mock.patch.object(study, 'PREDECESSOR', root), \
                 mock.patch.object(study.build.support, 'no_measurement') as quiet:
                with self.assertRaises(AssertionError): study.qualify(root)
                quiet.assert_not_called()
                self.assertFalse((root / 'bundle').exists())

    def test_packet_freezes_capacity_helpers(self):
        if (study.HERE / 'helpers').is_dir(): return
        with tempfile.TemporaryDirectory(prefix='scan-frontier-packet.') as directory:
            root = pathlib.Path(directory)
            study.freeze_packet(root)
            self.assertIn('def floor_slots(', (root / 'helpers/verify_full_cache.py').read_text())
            children = [study.child_path(root, p) for p in study.CAPACITIES]
            self.assertEqual(len(set(children)), 3)
            for child in children:
                subprocess.run(['sha256sum', '--check', '--quiet', 'campaign-inputs.sha256'], cwd=child, check=True)


if __name__ == '__main__':
    unittest.main()
