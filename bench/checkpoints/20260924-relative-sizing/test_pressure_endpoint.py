"""Offline pressure-run guards; never touch the raw device or start a service."""
import pathlib
import subprocess
import unittest
from unittest import mock
import pressure_endpoint as candidate


class PressureEndpointTests(unittest.TestCase):
    def test_frozen_workload_and_guards(self):
        text = candidate.runner_text((candidate.prepare.TEMPLATE/'runner.sh').read_text())
        for token in ('[[ $workload == M1 || $workload == E ]] || fail qualification-profile',
            'device-identity', 'benchmark-lock', 'predecessor-identity', 'original-permissions',
            'fresh-pool-header', 'axiom.page_cache_bytes=65536',
            'axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.trlmap_governor_fpr=0.025',
            'operations=20000000', 'operations=200000000', 'operations=1000000000',
            'reads=0; updates=0; inserts=0.05; scans=0.95',
            'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1', candidate.MARKER):
            self.assertIn(token, text)
        self.assertNotIn('[[ $workload == M1 || $workload == E || $workload == F ]]', text)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)

    def test_identity(self):
        root = pathlib.Path('/candidate'); sha = 'a'*64
        for workload in ('E', 'M1'):
            for qualification, phase in ((True, 'qualify'), (False, '5b')):
                config = dict(root=str(root), candidate='foreground-pressure', revision=candidate.REVISION,
                    qualification_only=qualification, **candidate.arm(workload, qualification),
                    binary_sha256=sha, predecessor=str(candidate.INITIAL),
                    unit='axiom-ycsb-eval-static-pressure-'+workload.lower()+'-'+phase+'-test.service')
                with mock.patch.object(candidate, 'digest', return_value=sha):
                    candidate.identity(root, config, workload, qualification)
                    for key, value in (('records', 1), ('operations', 1), ('sharing', False),
                        ('sharing', 'true'), ('workload', 'F'), ('revision', 'grouped-scan-growth-v7'),
                        ('revision', 'foreground-pressure-growth-v8'),
                        ('revision', 'foreground-pressure-growth-v9'),
                        ('qualification_only', int(qualification)), ('unit', 'other.service'),
                        ('binary_sha256', 'b'*64)):
                        with self.subTest(key=key), self.assertRaises(RuntimeError):
                            candidate.identity(root, dict(config, **{key:value}), workload, qualification)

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

    def test_unrequested_initial_arm_rejected(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=2**40)), \
             mock.patch.object(candidate, 'initial_completed') as check:
            for workload, qualification in (('M1', True), ('E', False), ('F', True)):
                with self.assertRaises(RuntimeError):
                    candidate.launch(workload=workload, qualification=qualification)
            check.assert_not_called()


if __name__ == '__main__': unittest.main()
