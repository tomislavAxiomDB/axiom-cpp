"""Offline grouped endpoint guards; no native launch or device access."""
import pathlib
import subprocess
import unittest
from unittest import mock
import grouped_endpoint as candidate


class GroupedEndpointTests(unittest.TestCase):
    def test_frozen_workload_and_guards(self):
        text = candidate.runner_text((candidate.prepare.TEMPLATE/'runner.sh').read_text())
        for token in ('[[ $workload == E ]] || fail qualification-profile',
            'device-identity', 'benchmark-lock', 'predecessor-identity',
            'original-permissions', 'fresh-pool-header', 'axiom.page_cache_bytes=65536',
            'axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.trlmap_governor_fpr=0.025',
            'operations=20000000', 'operations=200000000',
            'reads=0; updates=0; inserts=0.05; scans=0.95', candidate.MARKER):
            self.assertIn(token, text)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)

    def test_identity(self):
        root = pathlib.Path('/candidate'); sha = 'a'*64
        for qualification, phase in ((True, 'qualify'), (False, '5b')):
            config = dict(root=str(root), candidate='grouped-growth-E', revision=candidate.REVISION,
                qualification_only=qualification, **candidate.arm(qualification), binary_sha256=sha,
                predecessor=str(candidate.INITIAL), unit='axiom-ycsb-eval-static-grouped-'+phase+'-test.service')
            with mock.patch.object(candidate, 'digest', return_value=sha):
                candidate.identity(root, config, qualification)
                for key, value in (('records', 1), ('operations', 1), ('sharing', False),
                    ('sharing', 'true'), ('workload', 'M1'), ('revision', 'actual-input-growth-v6'),
                    ('qualification_only', int(qualification)), ('unit', 'other.service'),
                    ('binary_sha256', 'b'*64)):
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        candidate.identity(root, dict(config, **{key:value}), qualification)

    def test_space_guard_precedes_changes(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=0)), \
             mock.patch.object(candidate, 'initial_completed') as check, \
             mock.patch.object(candidate.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError): candidate.launch()
            check.assert_not_called(); launch.assert_not_called()

    def test_failed_predecessor_cannot_launch(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=2**40)), \
             mock.patch.object(candidate, 'initial_completed', side_effect=RuntimeError('not complete')), \
             mock.patch.object(candidate.tempfile, 'mkdtemp') as allocate, \
             mock.patch.object(candidate.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError): candidate.launch()
            allocate.assert_not_called(); launch.assert_not_called()


if __name__ == '__main__': unittest.main()
