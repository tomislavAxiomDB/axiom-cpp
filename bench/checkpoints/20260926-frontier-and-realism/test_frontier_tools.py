#!/usr/bin/env python3
"""Dry runner/build tests: never launches a process that accesses a database."""
import pathlib
import subprocess
import tempfile
import unittest

import frontier_inputs as inputs
import build_frontier as build
import qualify_frontier as qualification
import frontier_campaign as campaign


class FrontierTools(unittest.TestCase):
    def test_packet_binds_new_helpers_without_mutating_frozen_ones(self):
        # Package-only test; neither a runner nor a benchmark is launched.
        # Skip recursively assembling a packet when this test runs in one.
        if (campaign.HERE / 'helpers').is_dir():
            return
        with tempfile.TemporaryDirectory(prefix='axiom-frontier-packet-test.') as temporary:
            root = pathlib.Path(temporary)
            campaign.freeze_packet(root)
            helper = root / 'helpers/verify_full_cache.py'
            old = inputs.c.base.F_ROOT / 'runs/F-on/verify_full_cache.py'
            self.assertNotEqual(helper.stat().st_ino, old.stat().st_ino)
            self.assertIn('def floor_slots(', helper.read_text())
            self.assertNotIn('def floor_slots(', old.read_text())
            self.assertIn('support_root=None', (root / 'transition_campaign.py').read_text())
            children = [campaign.child_path(root, point, profile)
                        for point in inputs.CACHE_BYTES for profile in inputs.c.GRIDS]
            self.assertEqual(len(set(children)), 4)
            for child in children:
                subprocess.run(['sha256sum', '--check', '--quiet', 'campaign-inputs.sha256'],
                               cwd=child, check=True)
                self.assertEqual((child / 'validate_phases.py').stat().st_ino,
                                 (root / 'validate_phases.py').stat().st_ino)

    def test_qualification_preserves_disposable_paths_and_counts(self):
        root = pathlib.Path('/home/ubuntu/frontier-qualification.never')
        scratch = pathlib.Path('/mnt/nvme1/frontier-qualification.never')
        for point, capacities in inputs.CACHE_BYTES.items():
            for engine, capacity in capacities.items():
                for mode in ('content', 'offered'):
                    dest, props = qualification.config(root, scratch, point, engine, mode)
                    self.assertEqual(props['loadthreadcount'], '16')
                    self.assertEqual(props['runthreadcount'], '96')
                    self.assertEqual(props['recordcount'], '64' if mode == 'content' else '10000000')
                    self.assertEqual(props['phase.output'], str(dest / 'phases.jsonl'))
                    prefix = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                    db = props[prefix + ('.dbname' if engine == 'rocks' else '.dbpath')]
                    self.assertTrue(db.startswith(str(scratch) + '/'))
                    key = {'axiom': 'axiom.page_cache_bytes', 'rocks': 'rocksdb.cache_size',
                           'splinter': 'splinterdb.cache_mb'}[engine]
                    self.assertEqual(int(props[key]), capacity // (2**20 if engine == 'splinter' else 1))
                    if engine == 'axiom':
                        self.assertEqual(props['axiom.storage_backend'], 'directory')
                        self.assertEqual(props['axiom.disable_wal'], 'true')
                        self.assertEqual(props['axiom.page_cache_idle_tail_policy'], 'drain')
                    if mode == 'offered':
                        self.assertEqual(props['offered.queue_capacity'], '65536')

    def test_cache_only_runner_changes(self):
        root = pathlib.Path('/home/ubuntu/frontier-test.never-launched')
        for point, capacities in inputs.CACHE_BYTES.items():
            for profile, rates in inputs.c.GRIDS.items():
                inputs.configure(root, profile, point)
                runners = {'axiom': inputs.c.inputs.axiom_runner(),
                           'rocks': inputs.c.inputs.rocks_runner(root),
                           'splinter': inputs.c.inputs.splinter_runner()}
                for engine, text in runners.items():
                    subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                    self.assertIn(f'--cache-bytes {capacities[engine]}', text)
                    self.assertIn('--clients 96 --schedule', text)
                    self.assertIn('-p loadthreadcount=16 ', text)
                    self.assertIn('-p offered.rates=' + ','.join(map(str, rates)), text)
                    self.assertIn('flock -n 9', text)
                    self.assertIn('permission_restore', text)
                    self.assertIn('completed-results.sha256', text)
                self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
                self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
                self.assertIn(f'--floor-bytes {capacities["axiom"]}', runners['axiom'])
                self.assertIn('rocksdb.cache_shard_bits=6', runners['rocks'])
                self.assertIn('--cache-shard-bits 6', runners['rocks'])
                self.assertIn('splinterdb.memtable_mb=192', runners['splinter'])
                self.assertIn('splinterdb.checkpoint_mb=4352', runners['splinter'])
                self.assertIn('splinterdb.load_normal_bg=32', runners['splinter'])
                self.assertIn('normal_bg=16', runners['splinter'])

    def test_future_build_cannot_overwrite_old_outputs(self):
        root = pathlib.Path('/home/ubuntu/frontier-build.never')
        scratch = pathlib.Path('/mnt/nvme1/frontier-build.never')
        commands = build.commands(root, scratch)
        for item in commands:
            argv = item['argv']
            output = pathlib.Path(argv[argv.index('-o') + 1])
            self.assertIn(output.parent, (scratch, root / 'bin'))
            self.assertNotIn('/mnt/nvme1/axiom-phase-build.ur3cy6fe/rocks-adapter.o', argv)
        self.assertIn(str(root / 'source/rocksdb/rocksdb_db.cc'), commands[0]['argv'])
        self.assertIn('/mnt/nvme1/axiom-phase-build.ur3cy6fe/offered_driver.o', commands[1]['argv'])
        self.assertIn('/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install/lib/librocksdb.a',
                      commands[1]['argv'])


if __name__ == '__main__':
    unittest.main()
