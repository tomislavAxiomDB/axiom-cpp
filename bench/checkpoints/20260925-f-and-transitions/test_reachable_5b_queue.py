#!/usr/bin/env python3
"""Offline queue lifecycle checks: no service, device or native benchmark work."""
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import run_reachable_5b as queue


class QueueTests(unittest.TestCase):
    def test_existing_runner_is_static_mixed_with_original_guards(self):
        text = (queue.TEMPLATE / 'runner.sh').read_text()
        for token in ('flock -n 9', 'fail device-identity', 'fail device-mounted',
                      'fail device-open', 'fail device-io-inflight', 'fail predecessor-identity',
                      'fail predecessor-incomplete', 'fail binary-hash', 'operations=1000000000',
                      'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1',
                      '-p loadthreadcount=16 -p runthreadcount=96',
                      '-p axiom.memtable_pipeline_budget_bytes=637534208',
                      '-p axiom.page_cache_bytes=65536', '-p axiom.trlmap_governor_fpr=0.025',
                      'same_tier_scans=complete_substantial_cohort'):
            self.assertIn(token, text)
        self.assertNotIn('phase.schedule=', text)

    def run_continuation(self, *, fail_report=False):
        with tempfile.TemporaryDirectory(prefix='reachable-queue-offline.') as temporary:
            root = pathlib.Path(temporary)
            (root / 'launcher-hold.json').write_text(json.dumps(dict(state='HELD')))
            events = []

            def report(_):
                events.append('report')
                if fail_report:
                    raise RuntimeError('native validation failed')

            def thaw(argv, **_):
                self.assertEqual(argv, ['systemctl', '--user', 'thaw', queue.COORDINATOR])
                events.append('thaw')

            with mock.patch.object(queue, 'identity', return_value={'unit': 'candidate.service'}), \
                 mock.patch.object(queue, 'coordinator'), \
                 mock.patch.object(queue, 'publish') as publish, \
                 mock.patch.object(queue, 'show', return_value={'ActiveState': 'inactive'}), \
                 mock.patch.object(queue, 'launch_after_predecessor', side_effect=lambda _: events.append('launch')), \
                 mock.patch.object(queue, 'report', side_effect=report), \
                 mock.patch.object(queue, 'command', return_value='root:disk 660\n'), \
                 mock.patch.object(queue.subprocess, 'run', side_effect=thaw):
                if fail_report:
                    with self.assertRaisesRegex(RuntimeError, 'native validation failed'):
                        queue.continuation(root)
                    self.assertEqual(events, ['launch', 'report'])
                    self.assertEqual(publish.call_args.args[1], 'HALTED')
                    self.assertEqual(json.loads((root / 'launcher-hold.json').read_text())['state'], 'HELD')
                else:
                    queue.continuation(root)
                    self.assertEqual(events, ['launch', 'report', 'thaw'])
                    self.assertEqual(publish.call_args.args[1], 'COMPLETE')
                    self.assertEqual(json.loads((root / 'launcher-hold.json').read_text())['state'], 'RELEASED')

    def test_release_only_after_regression_report(self):
        self.run_continuation()

    def test_failed_regression_cannot_release_queue(self):
        self.run_continuation(fail_report=True)

    def test_coordinator_rejects_pid_reuse_and_unexpected_thaw(self):
        with tempfile.TemporaryDirectory(prefix='reachable-identity-offline.') as temporary:
            root = pathlib.Path(temporary)
            (root / 'candidate.json').write_text(json.dumps(dict(
                coordinator_pid='3560768', coordinator_ticks='100')))
            live = dict(MainPID='3560768', ActiveState='active', FreezerState='frozen')
            with mock.patch.object(queue, 'show', return_value=live), \
                 mock.patch.object(queue, 'ticks', return_value='101'):
                with self.assertRaises(Exception):
                    queue.coordinator(root, 'frozen')
            live['FreezerState'] = 'running'
            with mock.patch.object(queue, 'show', return_value=live), \
                 mock.patch.object(queue, 'ticks', return_value='100'):
                with self.assertRaises(Exception):
                    queue.coordinator(root, 'frozen')


if __name__ == '__main__':
    unittest.main()
