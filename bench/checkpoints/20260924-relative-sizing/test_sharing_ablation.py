"""Offline sharing-off launch/identity tests: no benchmark or device access."""
import pathlib
import subprocess
import unittest
from unittest import mock

import sharing_ablation as candidate


class SharingAblationTests(unittest.TestCase):
    def test_requested_work_and_unchanged_runner(self):
        self.assertEqual(candidate.arm('E'), dict(workload='E', records=5_000_000_000,
            operations=200_000_000, sharing=False))
        self.assertEqual(candidate.arm('M1')['operations'], 1_000_000_000)
        for workload, sharing in (('F', False), ('E', 'false'), ('M1', 0)):
            with self.assertRaises(RuntimeError):
                candidate.arm(workload, sharing)
        text = (candidate.INITIAL/'runner.sh').read_text()
        for token in ('device-identity', 'benchmark-lock', 'predecessor-identity',
            'original-permissions', 'fresh-pool-header', 'axiom.page_cache_bytes=65536',
            'axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.trlmap_governor_fpr=0.025',
            'axiom.disable_wal=true', '-p "axiom.page_cache_share_pipeline=$sharing"',
            'reads=0; updates=0; inserts=0.05; scans=0.95',
            'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1', candidate.MARKER):
            self.assertIn(token, text)
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)

    def test_identity(self):
        root = pathlib.Path('/candidate')
        for workload in ('E', 'M1'):
            config = dict(root=str(root), candidate='pipeline-sharing-ablation',
                revision=candidate.REVISION, qualification_only=False, **candidate.arm(workload),
                binary_sha256=candidate.SHA, predecessor=str(candidate.INITIAL), no_stop_request=True,
                sharing_on_reference=str(candidate.REFERENCES[workload]),
                unit='axiom-ycsb-eval-static-v10-'+workload.lower()+'-off-test.service')
            with mock.patch.object(candidate, 'digest', return_value=candidate.SHA):
                candidate.identity(root, config, workload)
                for key, value in (('records', 1), ('operations', 1), ('sharing', True),
                    ('sharing', 0), ('sharing', 'false'), ('workload', 'F'),
                    ('revision', 'foreground-pressure-growth-v9'), ('qualification_only', 0),
                    ('no_stop_request', False), ('unit', 'other.service'),
                    ('sharing_on_reference', '/other'), ('binary_sha256', 'a'*64)):
                    with self.subTest(workload=workload, key=key), self.assertRaises(RuntimeError):
                        candidate.identity(root, dict(config, **{key:value}), workload)
                if workload == 'E':
                    with self.assertRaises(RuntimeError):
                        candidate.identity(root, dict(config, predecessor='/other'), workload)

    def test_changed_binary_or_runner_rejected(self):
        root = pathlib.Path('/candidate')
        config = dict(root=str(root), candidate='pipeline-sharing-ablation',
            revision=candidate.REVISION, qualification_only=False, **candidate.arm('E'),
            binary_sha256=candidate.SHA, predecessor=str(candidate.INITIAL), no_stop_request=True,
            sharing_on_reference=str(candidate.REFERENCES['E']),
            unit='axiom-ycsb-eval-static-v10-e-off-test.service')
        for hashes in (['b'*64], [candidate.SHA, 'b'*64, 'c'*64]):
            with mock.patch.object(candidate, 'digest', side_effect=hashes), self.assertRaises(RuntimeError):
                candidate.identity(root, config, 'E')

    def test_space_guard_precedes_mutation(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=0)), \
             mock.patch.object(candidate, 'initial_completed') as check, \
             mock.patch.object(candidate.tempfile, 'mkdtemp') as allocate, \
             mock.patch.object(candidate.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError): candidate.launch()
            check.assert_not_called(); allocate.assert_not_called(); launch.assert_not_called()
            with self.assertRaises(RuntimeError): candidate.start()

    def test_failed_initial_cannot_launch(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=2**40)), \
             mock.patch.object(candidate, 'initial_completed', side_effect=RuntimeError('still running')), \
             mock.patch.object(candidate.tempfile, 'mkdtemp') as allocate, \
             mock.patch.object(candidate.subprocess, 'run') as launch:
            with self.assertRaises(RuntimeError): candidate.launch()
            allocate.assert_not_called(); launch.assert_not_called()

    def test_order_and_failed_e_predecessor(self):
        with mock.patch.object(candidate.shutil, 'disk_usage', return_value=mock.Mock(free=2**40)), \
             mock.patch.object(candidate, 'initial_completed') as check, \
             mock.patch.object(candidate, 'completed', side_effect=RuntimeError('E incomplete')) as prior, \
             mock.patch.object(candidate.tempfile, 'mkdtemp') as allocate:
            with self.assertRaises(RuntimeError): candidate.launch(workload='M1')
            with self.assertRaises(RuntimeError): candidate.launch(pathlib.Path('/previous'), 'E')
            with self.assertRaises(RuntimeError): candidate.launch(pathlib.Path('/previous'), 'M1')
            check.assert_not_called(); allocate.assert_not_called()
            prior.assert_called_once_with(pathlib.Path('/previous'), 'E')


if __name__ == '__main__':
    unittest.main()
