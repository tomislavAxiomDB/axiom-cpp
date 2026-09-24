#!/usr/bin/env python3
import os
import pathlib
import subprocess
import tempfile
import unittest

import splinter_lock_fix_campaign as campaign


class LockFixCampaignTests(unittest.TestCase):
    def setUp(self):
        self.original = (campaign.ORIGINAL / 'runner.sh').read_text()
        self.runner = campaign.runner_text(self.original)

    def test_native_profile_and_lifecycle_unchanged(self):
        marker = '[[ $records == 5000000000 || $records == 10000000 ]]'
        self.assertEqual(self.runner.split(marker)[1], self.original.split(marker)[1])
        self.assertEqual(self.runner.split('prior_status=')[0], self.original.split('prior_status=')[0])
        subprocess.run(['bash', '-n'], input=self.runner, text=True, check=True)

    def test_changed_template_rejected(self):
        with self.assertRaises(RuntimeError):
            campaign.runner_text(self.original.replace('validation) == PASS', 'validation) == IGNORE'))

    def branch(self, **changes):
        text = 'case $predecessor_terminal_kind in\n' + self.runner.split(
            'case $predecessor_terminal_kind in\n', 1)[1].split('\nesac', 1)[0] + '\nesac\n'
        env = dict(os.environ, predecessor_terminal_kind='explicitly-stopped', records='10000000',
            predecessor=str(campaign.PRIOR), prior_status='unused',
            prior_unit='axiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service',
            prior_service_pid='1787233', prior_service_ticks='61002328',
            prior_ycsb_pid='1787543', prior_ycsb_ticks='61008571', prior_wrapper_pid='1787540',
            FIXTURE_STATE='FAILED', FIXTURE_EXIT='143', FIXTURE_VALIDATION='FAIL',
            FIXTURE_STOP=campaign.STOP_UTC, FIXTURE_EXHAUSTED='1')
        env.update(changes)
        script = '''set -e
fail() { exit 29; }
sha256sum() { return 0; }
field() {
    case $2 in
        state) printf '%s' "$FIXTURE_STATE" ;;
        exit) printf '%s' "$FIXTURE_EXIT" ;;
        validation) printf '%s' "$FIXTURE_VALIDATION" ;;
        stop_request_utc) printf '%s' "$FIXTURE_STOP" ;;
        stop_authorization_exhausted) printf '%s' "$FIXTURE_EXHAUSTED" ;;
        *) return 1 ;;
    esac
}
'''
        return subprocess.run(['bash'], input=script + text, env=env,
                              text=True, capture_output=True).returncode

    def test_exact_stopped_qualification_accepted(self):
        self.assertEqual(self.branch(), 0)

    def test_stopped_full_replacement_or_wrong_receipt_rejected(self):
        for change in ({'records': '5000000000'}, {'prior_ycsb_pid': '999999'},
                       {'prior_ycsb_ticks': '61008572'}, {'FIXTURE_STOP': '2026-09-24T02:19:13Z'},
                       {'FIXTURE_EXHAUSTED': '0'}, {'FIXTURE_STATE': 'RUNNING'}):
            with self.subTest(change=change):
                self.assertEqual(self.branch(**change), 29)

    def test_completed_branch_stays_strict(self):
        self.assertEqual(self.branch(predecessor_terminal_kind='completed'), 29)
        self.assertEqual(self.branch(predecessor_terminal_kind='completed', FIXTURE_STATE='EXITED',
            FIXTURE_EXIT='0', FIXTURE_VALIDATION='PASS'), 0)

    def test_full_arm_cannot_skip_qualification(self):
        with tempfile.TemporaryDirectory(prefix='splinter-fix-runner-test-') as name:
            root = pathlib.Path(name)
            (root / 'runs').mkdir()
            with self.assertRaisesRegex(RuntimeError, 'full run requires completed qualification'):
                campaign.prepare_arm(root, dict(tag='fixture', run_files=[]), 'mixed',
                    5000000000, campaign.PRIOR, {})


if __name__ == '__main__':
    unittest.main()
