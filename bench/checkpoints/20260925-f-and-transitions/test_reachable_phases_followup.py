#!/usr/bin/env python3
"""Offline handoff checks; no native work or service/device actions."""
import json
import pathlib
import tempfile
import unittest
from unittest import mock
import reachable_phases_followup as queue


class FollowupTests(unittest.TestCase):
    def test_exact_existing_sequence_and_guards(self):
        runner = (queue.TEMPLATE / 'runner.sh').read_text()
        for token in ('flock -n 9', 'fail device-identity', 'fail device-mounted',
            'fail device-open', 'fail device-io-inflight', 'fail predecessor-identity',
            'fail predecessor-incomplete', 'fail binary-hash', '-p loadthreadcount=16 -p runthreadcount=96',
            '-p axiom.memtable_pipeline_budget_bytes=637534208', '-p axiom.page_cache_bytes=65536',
            '-p axiom.trlmap_governor_fpr=0.025', '-p "axiom.page_cache_share_pipeline=$sharing"',
            'phase.schedule=C:300000,A:300000,E:300000,M1:300000,C:300000', 'phase.seed=20260925',
            'same_tier_scans=complete_substantial_cohort'):
            self.assertIn(token, runner)
        self.assertEqual(runner, queue.phases.transition_inputs.axiom_runner())

    def lifecycle(self, fail=None):
        with tempfile.TemporaryDirectory(prefix='reachable-phase-offline.') as temporary:
            root = pathlib.Path(temporary)
            (root / 'scheduler-transfer.json').write_text('{}')
            events = []

            def event(name, result=None):
                def call(*_):
                    events.append(name)
                    if fail == name:
                        raise RuntimeError(name + ' failed')
                    return result
                return call

            with mock.patch.object(queue, 'identity', return_value={'arm_unit': 'sequence.service'}), \
                 mock.patch.object(queue, 'check_transfer'), \
                 mock.patch.object(queue, 'show', return_value={'ActiveState': 'inactive'}), \
                 mock.patch.object(queue, 'publish') as publish, \
                 mock.patch.object(queue, 'report_mixed', side_effect=event('mixed-report', {})), \
                 mock.patch.object(queue, 'launch_sequence', side_effect=event('launch', root / 'arm')), \
                 mock.patch.object(queue, 'report_sequence', side_effect=event('sequence-report')), \
                 mock.patch.object(queue, 'release_original', side_effect=event('release')):
                if fail:
                    with self.assertRaisesRegex(RuntimeError, fail + ' failed'):
                        queue.continuation(root)
                    self.assertEqual(publish.call_args.args[1], 'HALTED')
                    self.assertNotIn('release', events)
                else:
                    queue.continuation(root)
                    self.assertEqual(events, ['mixed-report', 'launch', 'sequence-report', 'release'])
                    self.assertEqual(publish.call_args.args[1], 'COMPLETE')
            return events

    def test_requested_order_and_release_after_both_reports(self):
        self.lifecycle()

    def test_failed_mixed_does_not_launch(self):
        self.assertEqual(self.lifecycle('mixed-report'), ['mixed-report'])

    def test_failed_sequence_does_not_release(self):
        self.assertEqual(self.lifecycle('sequence-report'), ['mixed-report', 'launch', 'sequence-report'])

    def test_scheduler_pid_reuse_rejected_before_native_action(self):
        cfg = dict(old_queue_pid='3677512', old_queue_ticks='100')
        with mock.patch.object(queue, 'show', return_value=dict(MainPID='3677512', ActiveState='active',
                                                               FreezerState='running')), \
             mock.patch.object(queue, 'ticks', return_value='101'), \
             mock.patch.object(queue, 'check_live_native') as native:
            with self.assertRaises(Exception):
                queue.check_scheduler(cfg)
            native.assert_not_called()

    def test_wrong_transfer_does_not_release(self):
        with tempfile.TemporaryDirectory(prefix='reachable-transfer-offline.') as temporary:
            root = pathlib.Path(temporary)
            (root / 'scheduler-transfer.json').write_text(json.dumps(dict(state='REQUESTED')))
            with mock.patch.object(queue, 'identity', return_value={}), \
                 mock.patch.object(queue, 'show') as show:
                with self.assertRaises(Exception):
                    queue.check_transfer(root)
                show.assert_not_called()


if __name__ == '__main__':
    unittest.main()
