"""Offline E runner/identity checks; never launch or mutate database storage."""
import pathlib
import subprocess
import unittest
from unittest import mock
import endpoint


class EndpointTests(unittest.TestCase):
    def test_exact_engine_and_workload_contract(self):
        text = (endpoint.INITIAL/'runner.sh').read_text()
        changed = endpoint.runner_text(text)
        self.assertNotIn('[[ $workload == M1', changed)
        self.assertIn('[[ $workload == E ]] || fail qualification-profile', changed)
        for token in ('device-identity', 'benchmark-lock', 'predecessor-identity',
            'stop_authorization_exhausted', 'original-permissions', 'fresh-pool-header',
            'axiom.page_cache_bytes=65536', 'axiom.memtable_pipeline_budget_bytes=637534208',
            'axiom.trlmap_governor_fpr=0.025', 'operations=20000000', 'operations=200000000',
            'reads=0; updates=0; inserts=0.05; scans=0.95', 'growth_scope=all_disk_tiers'):
            self.assertIn(token, changed)
        subprocess.run(['bash', '-n'], input=changed, text=True, check=True)
        with self.assertRaises(RuntimeError):
            endpoint.runner_text(changed)

    def test_strict_identity(self):
        root = pathlib.Path('/candidate')
        for qualification, phase in ((True, 'qualify'), (False, '5b')):
            good = dict(root=str(root), candidate='all-tier-scan-endpoint',
                revision=endpoint.REVISION, binary_sha256=endpoint.SHA,
                qualification_only=qualification, predecessor=str(endpoint.INITIAL),
                unit='axiom-ycsb-eval-static-endpoint-'+phase+'-test.service',
                **endpoint.arm(qualification))
            endpoint.identity(root, good, qualification)
            for key, value in (('root', '/wrong'), ('candidate', 'relative-sizing'),
                ('revision', 'scan-pressure-v4'), ('binary_sha256', '0'*64),
                ('qualification_only', not qualification), ('qualification_only', int(qualification)),
                ('sharing', False), ('sharing', 'true'), ('workload', 'M1'),
                ('records', 1), ('operations', 1), ('unit', 'wrong.service')):
                with self.subTest(qualification=qualification, key=key), self.assertRaises(RuntimeError):
                    endpoint.identity(root, dict(good, **{key:value}), qualification)
            if qualification:
                with self.assertRaises(RuntimeError):
                    endpoint.identity(root, dict(good, predecessor='/old-stopped'), qualification)

    def test_fixed_scales_and_mode(self):
        self.assertEqual(endpoint.arm(True), dict(workload='E', records=10_000_000,
                         operations=20_000_000, sharing=True))
        self.assertEqual(endpoint.arm(False), dict(workload='E', records=5_000_000_000,
                         operations=200_000_000, sharing=True))
        for value in (None, 'true', 0, 1):
            with self.assertRaises(RuntimeError):
                endpoint.arm(value)

    def test_space_guard_precedes_mutation(self):
        with mock.patch.object(endpoint.shutil, 'disk_usage', return_value=mock.Mock(free=0)), \
             mock.patch.object(endpoint, 'initial_completed') as check, \
             mock.patch.object(endpoint.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError):
                endpoint.launch()
            check.assert_not_called()
            launch.assert_not_called()


if __name__ == '__main__':
    unittest.main()
