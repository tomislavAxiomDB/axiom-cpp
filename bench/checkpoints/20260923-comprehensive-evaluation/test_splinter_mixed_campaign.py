#!/usr/bin/env python3
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import splinter_mixed_campaign as campaign


class MixedCampaignTests(unittest.TestCase):
    def foreground_fixture(self, prior):
        candidate = dict(root=str(prior), candidate='foreground-byte-folds', qualification_only=False,
            records=5000000000, operations=1000000000, unit='fixture.service', binary_sha256='fixture-sha')
        (prior / 'candidate.json').write_text(json.dumps(candidate))
        status = dict(unit='fixture.service', result_dir=str(prior), state='RUNNING',
            started_utc='2026-09-23T20:34:50Z', service_pid='11', service_start_ticks='22',
            ycsb_pid='33', ycsb_start_ticks='44', wrapper_pid='55')
        self.write_status(prior, status)
        (prior / 'run.log').write_text('scan_fold_demand=foreground_bytes idle_delay_scope=l0_close\n')
        return campaign.foreground_predecessor(prior), status

    def write_status(self, prior, status):
        (prior / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in status.items()))

    def test_qualification_precedes_full_and_no_rerun_action(self):
        self.assertEqual(list(campaign.ARMS), ['qualify-mixed', 'mixed'])
        self.assertEqual(campaign.ARMS['qualify-mixed'], (10000000, 20000000))
        self.assertEqual(campaign.ARMS['mixed'], (5000000000, 1000000000))
        source = pathlib.Path(campaign.__file__).read_text()
        self.assertIn('no automatic restart', source)
        self.assertNotIn('systemctl stop', source)
        self.assertNotIn('os.kill', source)

    def test_failed_preceding_campaign_cannot_launch(self):
        with tempfile.TemporaryDirectory(prefix='axiom-mixed-prior-test-') as name:
            prior = pathlib.Path(name)
            (prior / 'campaign.json').write_text(json.dumps({'unit': 'fixture.service'}))
            (prior / 'campaign-status.json').write_text(json.dumps({'state': 'HALTED'}))
            config = {'prior_campaign_sha256': campaign.support.digest(prior / 'campaign.json')}
            with mock.patch.object(campaign, 'PRIOR', prior), \
                 mock.patch.object(campaign.support, 'live') as live:
                with self.assertRaisesRegex(RuntimeError, 'preceding campaign did not complete'):
                    campaign.wait_for_prior(prior, config)
                live.assert_not_called()

    def test_full_arm_requires_qualification_receipt_and_exact_predecessor(self):
        with tempfile.TemporaryDirectory(prefix='axiom-mixed-arm-test-') as name:
            root = pathlib.Path(name)
            (root / 'runs').mkdir()
            prior = root / 'fixture-prior'
            prior.mkdir()
            for filename in ('tracked-service.status', 'input.sha256', 'manifest.sha256', 'summary.json'):
                (prior / filename).write_text('{}\n')
            campaign.support.freeze(prior, 'completed-results.sha256', [prior / 'summary.json'])
            (root / 'runner.sh').write_text('#!/usr/bin/env bash\nexit 0\n')
            config = dict(tag='fixture', run_files=['runner.sh'])
            old = dict(unit='fixture.service', service_pid='1', service_start_ticks='2',
                       ycsb_pid='3', ycsb_start_ticks='4', wrapper_pid='5')
            for arm, records in (('qualify-mixed', 10000000), ('mixed', 5000000000)):
                result, unit, argv = campaign.prepare_arm(root, config, arm, records, prior, old)
                identity = campaign.support.fields(result / 'run-identity.env')
                self.assertEqual(identity['records'], str(records))
                self.assertEqual(identity['prior_ycsb_ticks'], '4')
                self.assertEqual(identity['prior_wrapper_pid'], '5')
                self.assertIn('axiom-ycsb-eval-splinter-mixed-fixture-', unit)
                self.assertEqual(argv[-1], '--inside')
                self.assertEqual((result / 'qualification/fresh-result.json').exists(), records == 5000000000)
                campaign.support.command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)

    def test_foreground_waits_for_exact_completed_identity_and_revalidates(self):
        with tempfile.TemporaryDirectory(prefix='axiom-mixed-foreground-test-') as name:
            root = pathlib.Path(name)
            config, status = self.foreground_fixture(root)
            def finish(_):
                self.write_status(root, dict(status, state='EXITED', exit='0'))
            with mock.patch.object(campaign.support, 'live', side_effect=[
                    {'MainPID': '11', 'ActiveState': 'active'},
                    {'MainPID': '0', 'ActiveState': 'inactive'}]), \
                 mock.patch.object(campaign.support, 'publish') as publish, \
                 mock.patch.object(campaign.time, 'sleep', side_effect=finish), \
                 mock.patch.object(campaign.static_campaign, 'SHA', 'original'), \
                 mock.patch.object(campaign.static_campaign, 'verify_completed',
                                   return_value=(dict(status, state='EXITED'), {})) as verify:
                prior, old = campaign.wait_for_prior(root, config)
                self.assertEqual(prior, root)
                self.assertEqual(old['service_pid'], '11')
                self.assertEqual(campaign.static_campaign.SHA, 'fixture-sha')
                publish.assert_called_once()
                verify.assert_called_once_with(root, 'fixture.service', campaign.static_campaign.ARMS['M1-on'])

    def test_failed_replaced_or_vanished_foreground_cannot_launch(self):
        with tempfile.TemporaryDirectory(prefix='axiom-mixed-foreground-test-') as name:
            root = pathlib.Path(name)
            config, status = self.foreground_fixture(root)
            for changes in ({'state': 'FAILED'}, {'state': 'EXITED', 'exit': '143'},
                            {'service_pid': '12'}, {'ycsb_start_ticks': '45'}, {}):
                with self.subTest(changes=changes):
                    self.write_status(root, dict(status, **changes))
                    with mock.patch.object(campaign.support, 'live', return_value={
                            'MainPID': '0', 'ActiveState': 'inactive'}), \
                         mock.patch.object(campaign.static_campaign, 'verify_completed') as verify:
                        with self.assertRaises(RuntimeError):
                            campaign.wait_for_prior(root, config)
                        verify.assert_not_called()

    def test_foreground_qualification_or_changed_packet_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix='axiom-mixed-foreground-test-') as name:
            root = pathlib.Path(name)
            config, _ = self.foreground_fixture(root)
            candidate = json.loads((root / 'candidate.json').read_text())
            candidate['qualification_only'] = True
            (root / 'candidate.json').write_text(json.dumps(candidate))
            with self.assertRaisesRegex(RuntimeError, 'wrong foreground predecessor'):
                campaign.foreground_predecessor(root)
            with self.assertRaisesRegex(RuntimeError, 'preceding candidate changed'):
                campaign.wait_for_prior(root, config)


if __name__ == '__main__':
    unittest.main()
