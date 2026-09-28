#!/usr/bin/env python3
"""Offline only: source/runner isolation, qualified link inputs, future queue."""
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import variable_inputs as inputs
import build_variable as build
import qualify_variable as qualify
import variable_campaign as campaign


class VariableTools(unittest.TestCase):
    def test_runner_changes_only_value_model(self):
        root = pathlib.Path('/home/ubuntu/variable-test.never')
        for model in inputs.MODELS:
            for profile in inputs.c.GRIDS:
                inputs.configure(root, profile, model)
                runners = {'axiom': inputs.c.inputs.axiom_runner(), 'rocks': inputs.c.inputs.rocks_runner(root),
                           'splinter': inputs.c.inputs.splinter_runner()}
                for engine, text in runners.items():
                    subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                    self.assertIn('-p offered.value_lengths=' + model, text)
                    self.assertIn('--value-model ' + model, text)
                    self.assertIn('-p loadthreadcount=16', text)
                    self.assertIn('--clients 96', text)
                    self.assertIn('flock -n 9', text)
                    self.assertIn('completed-results.sha256', text)
                    self.assertIn('permission_restore', text)
                self.assertIn('axiom.page_cache_bytes=65536', runners['axiom'])
                self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
                self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
                self.assertIn('rocksdb.cache_size=65536', runners['rocks'])
                self.assertNotIn('rocksdb.cache_shard_bits=6', runners['rocks'])
                self.assertIn('splinterdb.cache_mb=6144', runners['splinter'])

    def test_future_build_replaces_common_objects_not_adapters(self):
        root = pathlib.Path('/home/ubuntu/variable-build.never')
        scratch = pathlib.Path('/mnt/nvme1/variable-build.never')
        commands = build.commands(root, scratch)
        for item in commands:
            argv = item['argv']
            self.assertIn(pathlib.Path(argv[argv.index('-o') + 1]).parent, (scratch, root / 'bin'))
            if item['label'].startswith('link-'):
                self.assertIn(str(scratch / 'offered_driver.o'), argv)
                self.assertIn(str(scratch / 'phase_metrics.o'), argv)
                self.assertIn(str(scratch / 'phase_driver.o'), argv)
                if 'native' in item['label']:
                    self.assertIn(str(scratch / 'test-variable-native.o'), argv)
        self.assertIn('/mnt/nvme1/axiom-phase-build.ur3cy6fe/rocks-adapter.o',
                      next(c['argv'] for c in commands if c['label'] == 'link-rocks'))

    def test_native_qualification_paths_and_shapes(self):
        root, scratch = pathlib.Path('/home/ubuntu/variable-qual.never'), pathlib.Path('/mnt/nvme1/variable-qual.never')
        for engine in ('axiom', 'rocks', 'splinter'):
            for model in (None, *inputs.MODELS):
                dest, p = qualify.config(root, scratch, engine, model, content=model is None)
                self.assertEqual(p['loadthreadcount'], '16')
                self.assertEqual(p['runthreadcount'], '96')
                self.assertEqual(p['recordcount'], '4096' if model is None else '10000000')
                self.assertEqual(p['phase.output'], str(dest / 'phases.jsonl'))
                prefix = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                key = prefix + ('.dbname' if engine == 'rocks' else '.dbpath')
                self.assertTrue(p[key].startswith(str(scratch) + '/'))
                if model is not None:
                    self.assertEqual(p['offered.value_lengths'], model)

    def test_predecessor_gate_blocks_build(self):
        with tempfile.TemporaryDirectory(prefix='variable-predecessor-test.') as directory:
            root = pathlib.Path(directory)
            (root / 'status.json').write_text('{"state":"RUNNING"}')
            with mock.patch.object(build, 'PREDECESSOR', root), \
                 mock.patch.object(build.prior.support, 'no_measurement') as quiet:
                with self.assertRaises(AssertionError):
                    build.build(root / 'must-not-exist')
                quiet.assert_not_called()
                self.assertFalse((root / 'must-not-exist').exists())

    def test_packet_freezes_source_and_unique_children(self):
        if (campaign.HERE / 'helpers').is_dir():
            return
        with tempfile.TemporaryDirectory(prefix='variable-packet-test.') as directory:
            root = pathlib.Path(directory)
            campaign.freeze_packet(root)
            for name in build.SOURCE_FILES:
                frozen = root / 'variable-source' / name
                original = build.prior.support.CORE / 'core' / name
                self.assertEqual(frozen.read_bytes(), original.read_bytes())
                self.assertNotEqual(frozen.stat().st_ino, original.stat().st_ino)
            children = [campaign.child_path(root, model, profile) for model in inputs.MODELS for profile in inputs.c.GRIDS]
            self.assertEqual(len(set(children)), 4)
            for child in children:
                subprocess.run(['sha256sum', '--check', '--quiet', 'campaign-inputs.sha256'], cwd=child, check=True)


if __name__ == '__main__':
    unittest.main()
