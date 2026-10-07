"""Namespace/control/capacity guards; no real storage or services."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import run_snapshot_namespace as runner


class NamespaceRunnerTests(unittest.TestCase):
    def test_retained_control_is_mandatory_before_packet_access(self):
        with patch.object(sys, 'argv', ['runner', '--packet', '/never-opened']), \
             patch.object(runner, 'verify_packet') as verify:
            with self.assertRaisesRegex(RuntimeError, 'retained control'):
                runner.lifecycle.main(packet_verifier=verify, require_retained_control=True)
            verify.assert_not_called()

    def test_existing_root_is_rejected_before_native_preflight(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / runner.PROFILE_PATH.name).write_bytes(runner.PROFILE_PATH.read_bytes())
            runner.lifecycle.save(root / 'manifest.json', {'qualification': {'state': 'PASS'},
                                   'files': {}, 'dynamic_libraries': {}})
            runner.lifecycle.save(root / 'experiment.json', {'workload': 'snapshot-namespace',
                'retained_pool': {'logical_root': '/retained/db', 'capacity_bytes': runner.PROFILE['raw_capacity_bytes']},
                'commands': {'axiom': [str(root / 'axiom-snapshot-namespace-reads'),
                                      '--db', '/retained/db', '--profile-lock', str(root / runner.PROFILE_PATH.name)]}})
            with patch.object(runner, 'preflight') as preflight:
                with self.assertRaisesRegex(RuntimeError, 'own child namespace'):
                    runner.verify_packet(root)
                preflight.assert_not_called()

    def test_raw_and_filesystem_headroom_are_both_required(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner.lifecycle.save(root / 'experiment.json', {
                'retained_pool': {'device': '/mock', 'physical_bytes': 2000, 'capacity_bytes': 1000},
                'raw_headroom': {'required_bytes': 500, 'basis': 'test fixture'}})
            for raw_free, fs_ready, ready in [(499, True, False), (500, False, False), (500, True, True)]:
                with self.subTest(raw_free=raw_free, fs_ready=fs_ready), \
                     patch.object(runner.lifecycle, 'identity_idle') as idle, \
                     patch.object(runner.lifecycle, 'capacity', return_value={'ready': fs_ready}), \
                     patch.object(runner.subprocess, 'check_output', return_value=json.dumps({'free_bytes': raw_free})) as read:
                    self.assertEqual(runner.capacity(root)['ready'], ready)
                    idle.assert_called_once()
                    self.assertIn('read_pool_headroom.py', read.call_args.args[0][3])


if __name__ == '__main__':
    unittest.main()
