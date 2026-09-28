#!/usr/bin/env python3
"""Lightweight scheduling/source guards; no compiler or native workloads."""
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock
import mixgraph_inputs as inputs
import build_mixgraph as build
import mixgraph_campaign as campaign


class MixGraphTools(unittest.TestCase):
    def test_profiles_and_guards(self):
        root = pathlib.Path('/home/ubuntu/mixgraph-test.never')
        inputs.configure(root)
        runners = {'axiom': inputs.c.inputs.axiom_runner(), 'rocks': inputs.c.inputs.rocks_runner(root),
                   'splinter': inputs.c.inputs.splinter_runner()}
        for text in runners.values():
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            for token in ('-p offered.workload_model=mixgraph-prefix', '-p fieldlength=43',
                          '-p requestdistribution=uniform', '--value-model mixgraph-prefix',
                          '-p loadthreadcount=16', '--clients 96', 'flock -n 9', 'permission_restore',
                          'completed-results.sha256', ','.join(map(str, inputs.RATES))):
                self.assertIn(token, text)
        self.assertIn('axiom.page_cache_bytes=65536', runners['axiom'])
        self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
        self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
        self.assertIn('rocksdb.cache_size=65536', runners['rocks'])
        self.assertIn('splinterdb.cache_mb=6144', runners['splinter'])

    def test_native_implementations_unchanged(self):
        with mock.patch.object(build.common, 'build') as invoke:
            build.build(pathlib.Path('/home/ubuntu/mixgraph-build.never'))
            kw = invoke.call_args.kwargs
            self.assertEqual(kw['native_test'], 'test_mixgraph_native')
            self.assertEqual(kw['profile_driver_test'], 'test_mixgraph_driver')
            self.assertEqual(kw['additional_tests'], ('test_mixgraph_model',))
            self.assertEqual(kw['calibrations'], [('mixgraph-750k', ['--calibrate', '750000'])])
        self.assertTrue({'mixgraph_model.h', 'offered_mixgraph.h', 'offered_workload.h'} <= set(build.common.SOURCE_FILES))
        commands = build.common.commands(pathlib.Path('/home/ubuntu/mix-build.never'), pathlib.Path('/mnt/nvme1/mix-build.never'))
        for item in commands:
            self.assertNotIn('compile-rocks-adapter', item['label'])
            if item['label'] == 'link-rocks': self.assertIn('/mnt/nvme1/axiom-phase-build.ur3cy6fe/rocks-adapter.o', item['argv'])

    def test_fresh_packet_has_no_shared_mutable_source(self):
        if (campaign.HERE / 'helpers').is_dir(): return
        with tempfile.TemporaryDirectory(prefix='mixgraph-packet-test.') as directory:
            root = pathlib.Path(directory); campaign.freeze_packet(root)
            for name in build.common.SOURCE_FILES:
                original = build.common.prior.support.CORE / 'core' / name
                frozen = root / 'mixgraph-source' / name
                self.assertEqual(original.read_bytes(), frozen.read_bytes())
                self.assertNotEqual(original.stat().st_ino, frozen.stat().st_ino)
            subprocess.run(['sha256sum', '--check', '--quiet', 'campaign-inputs.sha256'],
                           cwd=campaign.child_path(root), check=True)

    def test_deferral_and_current_run_are_explicit(self):
        self.assertEqual(build.PREDECESSOR.name, 'rocks-w32-m1-qkfq2w78')
        self.assertEqual(len(build.DEFERRED_UNITS), 5)
        with mock.patch.object(build.common.prior.base, 'command', return_value='331352'), \
             mock.patch.object(build.common.prior.base, 'completed') as completed:
            with self.assertRaises(AssertionError): build.predecessor_complete()
            completed.assert_not_called()


if __name__ == '__main__': unittest.main()
