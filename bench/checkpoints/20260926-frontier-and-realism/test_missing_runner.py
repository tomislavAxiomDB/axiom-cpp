#!/usr/bin/env python3
"""Offline runner/source isolation. This does not compile or run an engine."""
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import missing_inputs as inputs
import build_missing as build
import qualify_missing as qualify
import missing_campaign as campaign


class MissingRunner(unittest.TestCase):
    def test_settings_do_not_change_load_or_engine_budgets(self):
        root = pathlib.Path('/home/ubuntu/missing-test.never')
        for percent in inputs.PERCENTAGES:
            inputs.configure(root, percent)
            runners = {'axiom': inputs.c.inputs.axiom_runner(), 'rocks': inputs.c.inputs.rocks_runner(root),
                       'splinter': inputs.c.inputs.splinter_runner()}
            for text in runners.values():
                subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                self.assertIn('-p offered.missing_get_percent=' + str(percent), text)
                self.assertIn('--missing-get-percent ' + str(percent), text)
                self.assertIn('-p loadthreadcount=16', text)
                self.assertIn('--clients 96', text)
                self.assertIn('flock -n 9', text)
                self.assertIn('permission_restore', text)
                self.assertNotIn('offered.value_lengths=', text)
            self.assertIn('axiom.page_cache_bytes=65536', runners['axiom'])
            self.assertIn('axiom.trlmap_governor_fpr=0.025', runners['axiom'])
            self.assertIn('rocksdb.cache_size=65536', runners['rocks'])
            self.assertNotIn('rocksdb.cache_shard_bits=6', runners['rocks'])
            self.assertIn('splinterdb.cache_mb=6144', runners['splinter'])

    def test_builder_owns_all_changed_common_headers(self):
        self.assertTrue({'measurements.h', 'db_wrapper.h', 'offered_missing_gets.h', 'offered_schedule.h',
                         'offered_workload.h', 'phase_metrics.cc', 'phase_metrics.h', 'offered_driver.cc'}
                        <= set(build.common.SOURCE_FILES))
        with mock.patch.object(build.common, 'build') as invoke:
            build.build(pathlib.Path('/home/ubuntu/not-built'))
            kw = invoke.call_args.kwargs
            self.assertEqual(kw['native_test'], 'test_missing_native')
            self.assertEqual(kw['additional_tests'], ('test_missing_gets',))
            self.assertEqual(kw['manifest'], 'missing-build.sha256')
            self.assertEqual(len(kw['calibrations']), 4)
        with tempfile.TemporaryDirectory(prefix='missing-predecessor-test.') as directory:
            root = pathlib.Path(directory)
            (root / 'status.json').write_text('{"state":"RUNNING"}')
            with mock.patch.object(build, 'PREDECESSOR', root), \
                 mock.patch.object(build.common.prior.support, 'no_measurement') as idle:
                with self.assertRaises(AssertionError): build.build(root / 'forbidden')
                idle.assert_not_called()
                self.assertFalse((root / 'forbidden').exists())

    def test_native_paths_and_percentages(self):
        root, scratch = pathlib.Path('/home/ubuntu/missing-qual.never'), pathlib.Path('/mnt/nvme1/missing-qual.never')
        for engine in ('axiom', 'rocks', 'splinter'):
            for percent in (None, 10, 50, 100):
                dest, p = qualify.config(root, scratch, engine, percent)
                self.assertEqual(p['loadthreadcount'], '16')
                self.assertEqual(p['runthreadcount'], '96')
                self.assertEqual(p['recordcount'], '4096' if percent is None else '10000000')
                prefix = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                self.assertTrue(p[prefix + ('.dbname' if engine == 'rocks' else '.dbpath')].startswith(str(scratch) + '/'))
                if percent is not None:
                    self.assertEqual(p['offered.missing_get_percent'], str(percent))
                    self.assertEqual(p['phase.output'], str(dest / 'phases.jsonl'))
                    self.assertEqual(p['phase.schedule'], 'C:2000,C:2000,C:2000')

    def test_packet_is_separate_and_children_unique(self):
        if (campaign.HERE / 'helpers').is_dir(): return  # frozen copy already has packet hash gate
        with tempfile.TemporaryDirectory(prefix='missing-packet-test.') as directory:
            root = pathlib.Path(directory); campaign.freeze_packet(root)
            for name in build.common.SOURCE_FILES:
                frozen = root / 'missing-source' / name
                original = build.common.prior.support.CORE / 'core' / name
                self.assertEqual(frozen.read_bytes(), original.read_bytes())
                self.assertNotEqual(frozen.stat().st_ino, original.stat().st_ino)
            children = [campaign.child_path(root, p) for p in inputs.PERCENTAGES]
            self.assertEqual(len(set(children)), 2)
            for child in children:
                subprocess.run(['sha256sum', '--check', '--quiet', 'campaign-inputs.sha256'], cwd=child, check=True)


if __name__ == '__main__': unittest.main()
