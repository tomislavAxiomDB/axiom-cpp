"""Offline singleton endpoint guards; no native launch or device access."""
import pathlib
import subprocess
import unittest
from unittest import mock
import singleton_endpoint as candidate


class SingletonEndpointTests(unittest.TestCase):
    def test_frozen_workload_and_guards(self):
        text = candidate.prepare.runner_text((candidate.prepare.TEMPLATE/'runner.sh').read_text())
        text = candidate.endpoint.runner_text(text)
        for token in ('[[ $workload == E ]] || fail qualification-profile',
            'device-identity', 'benchmark-lock', 'predecessor-identity', 'stop_authorization_exhausted',
            'original-permissions', 'fresh-pool-header', 'axiom.page_cache_bytes=65536',
            'axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.trlmap_governor_fpr=0.025',
            'operations=20000000', 'operations=200000000',
            'reads=0; updates=0; inserts=0.05; scans=0.95', 'growth_scope=all_disk_tiers'):
            self.assertIn(token, text)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)

    def test_identity(self):
        root = pathlib.Path('/candidate'); sha = 'a'*64
        for qualification, phase in ((True, 'qualify'), (False, '5b')):
            config = dict(root=str(root), candidate='singleton-growth-E', revision=candidate.REVISION,
                qualification_only=qualification, **candidate.arm(qualification), binary_sha256=sha,
                predecessor=str(candidate.INITIAL), unit='axiom-ycsb-eval-static-singleton-'+phase+'-test.service')
            with mock.patch.object(candidate, 'digest', return_value=sha):
                candidate.identity(root, config, qualification)
                for key, value in (('records', 1), ('operations', 1), ('sharing', False),
                    ('sharing', 'true'), ('workload', 'M1'), ('revision', 'all-tier-growth-v5'),
                    ('qualification_only', int(qualification)), ('unit', 'other.service'),
                    ('binary_sha256', 'b'*64)):
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        candidate.identity(root, dict(config, **{key:value}), qualification)

    def test_no_wrong_stop_or_implicit_reuse(self):
        with mock.patch.object(candidate.support, 'fields', return_value={'service_pid':'1'}), \
             mock.patch.object(candidate.support, 'freeze') as freeze:
            with self.assertRaises(RuntimeError): candidate.stopped()
            freeze.assert_not_called()

    def test_space_guard_precedes_changes(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=0)), \
             mock.patch.object(candidate, 'stopped') as check, \
             mock.patch.object(candidate.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError): candidate.launch()
            check.assert_not_called(); launch.assert_not_called()


if __name__ == '__main__': unittest.main()
