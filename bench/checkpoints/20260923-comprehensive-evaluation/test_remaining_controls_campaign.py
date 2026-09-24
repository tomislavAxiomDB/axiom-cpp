#!/usr/bin/env python3
import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import remaining_controls_campaign as campaign


class ControlCampaignTests(unittest.TestCase):
    def status(self, prior, values):
        (prior / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in values.items()))

    def fixture(self, root):
        prior = root / 'runs/rocks-M1.fixture'
        prior.mkdir(parents=True)
        (root / 'campaign.json').write_text(json.dumps(dict(root=str(root), binary_sha256=campaign.rocks.BINARY_SHA)))
        status = dict(state='RUNNING', unit='axiom-ycsb-eval-rocks-mixed-fixture.service',
            result_dir=str(prior), started_utc='2026-09-24T03:49:12Z', service_pid='11',
            service_start_ticks='22', ycsb_pid='33', ycsb_start_ticks='44', wrapper_pid='55',
            engine='rocks', workload_letter='M1', records='5000000000', operations='1000000000')
        self.status(prior, status)
        for name in ('manifest.sha256', 'completed-results.sha256', 'summary.json'):
            (prior / name).write_text('{}\n')
        return prior, campaign.bind_rocks(prior), status

    def test_only_missing_off_controls_and_matching_builds(self):
        self.assertEqual(list(campaign.ARMS), ['qualify-M1-off', 'M1-off', 'E-off', 'F-off'])
        self.assertTrue(all(not a['sharing'] for a in campaign.ARMS.values()))
        self.assertEqual(campaign.ARMS['E-off']['operations'], 200000000)
        self.assertEqual(campaign.ARMS['F-off']['operations'], 1000000000)
        self.assertEqual(campaign.ARMS['M1-off']['profile'], 'foreground')
        self.assertEqual(campaign.ARMS['E-off']['profile'], campaign.ARMS['F-off']['profile'])
        self.assertNotEqual(campaign.PROFILES['foreground']['sha'], campaign.PROFILES['ef-matched']['sha'])

    def test_space_reservation_counts_small_qualification_separately(self):
        self.assertEqual(campaign.space_required(campaign.ARMS.values()), 1458 * 2**20)
        self.assertEqual(campaign.space_required(campaign.ARMS.values(), True), 1586 * 2**20)

    def test_only_exact_success_advances(self):
        with tempfile.TemporaryDirectory() as name:
            root = pathlib.Path(name)
            prior, config, status = self.fixture(root)
            def finish(_):
                self.status(prior, dict(status, state='EXITED', exit='0'))
            with mock.patch.object(campaign.support, 'live', side_effect=[
                {'MainPID': '11', 'ActiveState': 'active'}, {'MainPID': '0', 'ActiveState': 'inactive'}]), \
                 mock.patch.object(campaign.support, 'publish'), \
                 mock.patch.object(campaign.time, 'sleep', side_effect=finish), \
                 mock.patch.object(campaign.rocks, 'verify_completed') as verify:
                campaign.wait_for_rocks(root, config)
                verify.assert_called_once_with(prior, status['unit'], 5000000000, 1000000000)
                self.assertTrue((root / 'serial-predecessor.sha256').is_file())

    def test_failed_replaced_or_vanished_predecessor_cannot_advance(self):
        with tempfile.TemporaryDirectory() as name:
            root = pathlib.Path(name)
            prior, config, status = self.fixture(root)
            for changes in ({'state': 'FAILED'}, {'state': 'EXITED', 'exit': '143'},
                            {'ycsb_start_ticks': '45'}, {'service_pid': '12'}, {}):
                with self.subTest(changes=changes):
                    self.status(prior, dict(status, **changes))
                    with mock.patch.object(campaign.support, 'live', return_value={
                        'MainPID': '0', 'ActiveState': 'inactive'}), \
                         mock.patch.object(campaign.rocks, 'verify_completed') as verify:
                        with self.assertRaises(RuntimeError):
                            campaign.wait_for_rocks(root, config)
                        verify.assert_not_called()

    def test_wrong_scale_cannot_bind(self):
        with tempfile.TemporaryDirectory() as name:
            root = pathlib.Path(name)
            prior, _, status = self.fixture(root)
            self.status(prior, dict(status, records='10000000'))
            with self.assertRaisesRegex(RuntimeError, 'wrong Rocks predecessor'):
                campaign.bind_rocks(prior)

    def test_runner_change_preserves_native_command_and_validation(self):
        for profile in campaign.PROFILES.values():
            text = (pathlib.Path(profile['source']) / 'runner.sh').read_text()
            changed = campaign.static.replace_one(text, 'sha256sum -c predecessor.sha256',
                'sha256sum -c predecessor.sha256\nsha256sum -c serial-predecessor.sha256')
            self.assertEqual(text.split('command=(')[1], changed.split('command=(')[1])
            subprocess.run(['bash', '-n'], input=changed, text=True, check=True)


if __name__ == '__main__':
    unittest.main()
