#!/usr/bin/env python3
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import rocks_mixed_campaign as campaign


class RocksCampaignTests(unittest.TestCase):
    def write_status(self, path, status):
        (path / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in status.items()))

    def fixture(self, root):
        prior = root / 'runs/mixed'
        prior.mkdir(parents=True)
        config = dict(root=str(root), tag='fixture', binary_sha256=campaign.splinter.BINARY_SHA,
                      library_sha256=campaign.splinter.LIBRARY_SHA)
        (root / 'campaign.json').write_text(json.dumps(config))
        status = dict(unit='axiom-ycsb-eval-splinter-mixed-fixture-mixed.service',
            result_dir=str(prior), state='RUNNING', records='5000000000', operations='1000000000',
            workload_letter='M1', started_utc='2026-09-23T21:40:21Z',
            service_pid='11', service_start_ticks='22', ycsb_pid='33', ycsb_start_ticks='44', wrapper_pid='55')
        self.write_status(prior, status)
        return prior, campaign.bind_predecessor(prior), status

    def test_exact_success_is_required_before_advancement(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            prior, config, status = self.fixture(root)
            def finish(_):
                self.write_status(prior, dict(status, state='EXITED', exit='0'))
            with mock.patch.object(campaign.support, 'live', side_effect=[
                    {'ActiveState': 'active', 'MainPID': '11'},
                    {'ActiveState': 'inactive', 'MainPID': '0'}]), \
                 mock.patch.object(campaign.support, 'publish') as publish, \
                 mock.patch.object(campaign.time, 'sleep', side_effect=finish), \
                 mock.patch.object(campaign.splinter, 'verify_completed') as verify:
                self.assertEqual(campaign.wait_for_predecessor(root, config), prior)
                publish.assert_called_once()
                verify.assert_called_once_with(prior, status['unit'], 5000000000, 1000000000,
                    expected_library_sha=config['prior_library_sha256'])

    def test_patched_library_bound_exactly_and_unknown_library_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            prior, _, _ = self.fixture(root)
            config = json.loads((root / 'campaign.json').read_text())
            fixed = campaign.QUALIFIED_SPLINTER_LIBRARIES[1]
            config['library_sha256'] = fixed
            (root / 'campaign.json').write_text(json.dumps(config))
            bound = campaign.bind_predecessor(prior)
            self.assertEqual(bound['prior_library_sha256'], fixed)
            config['library_sha256'] = 'unqualified-library'
            (root / 'campaign.json').write_text(json.dumps(config))
            with self.assertRaisesRegex(RuntimeError, 'wrong/incomplete Splinter'):
                campaign.bind_predecessor(prior)

    def test_failure_replacement_or_vanishing_cannot_advance(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            prior, config, status = self.fixture(root)
            for change in ({'state': 'FAILED'}, {'state': 'EXITED', 'exit': '143'},
                           {'service_pid': '12'}, {'ycsb_start_ticks': '45'}, {}):
                with self.subTest(change=change):
                    self.write_status(prior, dict(status, **change))
                    with mock.patch.object(campaign.support, 'live', return_value={
                            'ActiveState': 'inactive', 'MainPID': '0'}), \
                         mock.patch.object(campaign.splinter, 'verify_completed') as verify:
                        with self.assertRaises(RuntimeError):
                            campaign.wait_for_predecessor(root, config)
                        verify.assert_not_called()

    def test_changed_profile_and_small_predecessor_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            prior, config, status = self.fixture(root)
            self.write_status(prior, dict(status, records='10000000'))
            with self.assertRaisesRegex(RuntimeError, 'wrong/incomplete Splinter'):
                campaign.bind_predecessor(prior)
            (root / 'campaign.json').write_text('{}')
            with self.assertRaisesRegex(RuntimeError, 'campaign changed'):
                campaign.wait_for_predecessor(root, config)

    def test_qualification_first_and_no_destructive_actions(self):
        self.assertEqual(list(campaign.ARMS.items()), [
            ('qualify-mixed', (10000000, 20000000)), ('mixed', (5000000000, 1000000000))])
        source = pathlib.Path(campaign.__file__).read_text()
        for forbidden in ('systemctl stop', 'os.kill', '.unlink(', 'shutil.rmtree'):
            self.assertNotIn(forbidden, source)
        self.assertIn('no automatic restart', source)
        self.assertIn('WAITING_FOR_STORAGE_READY', source)

    def test_completed_arm_rejects_wrong_counts_cache_or_wal(self):
        with tempfile.TemporaryDirectory() as directory:
            result = pathlib.Path(directory)
            status = dict(unit='fixture.service', result_dir=str(result), state='EXITED', exit='0',
                validation='PASS', engine='rocks', workload_letter='M1', records='10000000',
                operations='20000000', service_pid='999999991', ycsb_pid='999999992',
                wrapper_pid='999999993', service_start_ticks='1', ycsb_start_ticks='2')
            self.write_status(result, status)
            (result / 'ycsb').write_bytes(b'fixture binary')
            summary = dict(validation='PASS', engine='rocks', workload='M1', records=10000000,
                transactions=20000000, wal_enabled=False, cache_capacity_bytes=65536,
                mixed_logical_counts=dict(READ=10000000, UPDATE=4000000, INSERT=2000000,
                                          SCAN=2000000, READMODIFYWRITE=2000000))
            with mock.patch.object(campaign.support, 'live', return_value={
                    'MainPID': '0', 'ActiveState': 'inactive'}), \
                 mock.patch.object(campaign, 'BINARY_SHA', campaign.support.digest(result / 'ycsb')):
                for change in ({}, {'wal_enabled': True}, {'cache_capacity_bytes': 0},
                               {'transactions': 1000000000}, {'validation': 'FAIL'}):
                    with self.subTest(change=change):
                        (result / 'summary.json').write_text(json.dumps(dict(summary, **change)))
                        campaign.support.freeze(result, 'manifest.sha256', [result / 'ycsb'])
                        campaign.support.freeze(result, 'completed-results.sha256', [result / 'summary.json'])
                        if change:
                            with self.assertRaisesRegex(RuntimeError, 'wrong Rocks contract'):
                                campaign.verify_completed(result, 'fixture.service', 10000000, 20000000)
                        else:
                            self.assertEqual(campaign.verify_completed(
                                result, 'fixture.service', 10000000, 20000000), summary)


if __name__ == '__main__':
    unittest.main()
