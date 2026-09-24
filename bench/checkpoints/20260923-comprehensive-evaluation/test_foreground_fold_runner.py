#!/usr/bin/env python3
"""Offline checks; never launches/stops a native engine."""
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import prepare_foreground_fold as candidate


class Tests(unittest.TestCase):
    def test_preserved_runner_guards_and_profile(self):
        text = (candidate.BASE / 'runner.sh').read_text()
        subprocess.run(['bash', '-n'], input=text, text=True, check=True)
        for token in ('prior_stop_request_utc', 'stop_authorization_exhausted',
                      'stopped-results.sha256', 'fresh-pool-header', 'predecessor-identity',
                      'benchmark-lock', 'device-identity', 'device-mounted', 'device-has-holders',
                      'device-open', 'device-io-inflight', 'original-permissions',
                      'records == 5000000000 || $records == 10000000',
                      'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1',
                      'axiom.page_cache_bytes=65536', 'axiom.trlmap_governor_fpr=0.025',
                      'axiom.memtable_pipeline_budget_bytes=637534208'):
            self.assertIn(token, text)

    def test_full_cannot_bypass_qualification_or_launch_on_failure(self):
        with tempfile.TemporaryDirectory(prefix='axiom-foreground-fold-qualify.test.') as name:
            root = pathlib.Path(name)
            (root / 'candidate.json').write_text('{"candidate":"wrong","records":10000000}')
            with mock.patch.object(candidate.subprocess, 'run') as launch:
                with self.assertRaises(RuntimeError):
                    candidate.launch(root)
                launch.assert_not_called()

    def test_changed_stop_identity_rejected(self):
        original = candidate.support.fields
        def changed(path):
            fields = original(path)
            if path.name == 'tracked-service.status':
                fields['service_pid'] = '1'
            return fields
        with mock.patch.object(candidate.support, 'fields', side_effect=changed):
            with self.assertRaises(RuntimeError):
                candidate.stopped_predecessor()


if __name__ == '__main__':
    unittest.main()
