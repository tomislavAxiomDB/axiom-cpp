import copy
import pathlib
import unittest

import campaign_bftree as campaign
from validate_bftree import HEADROOM_MEMORY_PROFILE, HIGH_MEMORY_PROFILE, MEMORY_PROFILES
from watchdog_headroom_bftree import validate_receipt
from finalize_headroom_bftree import terminal_result


class HeadroomTests(unittest.TestCase):
    def fixtures(self):
        root = pathlib.Path('/owned/campaign')
        old = MEMORY_PROFILES[HIGH_MEMORY_PROFILE][1]
        plan = dict(order=['A'], memory_profile=HIGH_MEMORY_PROFILE, buffer_bytes=64 * 1024**3,
                    rss_limit_bytes=old, unit='old.service', tag='abcd1234')
        spec = dict(workload='A', memory_profile=HIGH_MEMORY_PROFILE, buffer_bytes=64 * 1024**3,
                    rss_limit_bytes=old, wal_enabled=False, unit='arm.service')
        tracked = dict(unit='arm.service', started_utc='2026-09-21T21:46:06Z')
        for index, name in enumerate(('service', 'ycsb', 'wrapper')):
            tracked[name + '_pid'] = str(100 + index)
            tracked[name + '_start_ticks'] = str(200 + index)
        receipt = dict(scope='watchdog_only_no_native_restart_or_deletion', root=str(root),
                       arm=str(root / 'runs/A'), requested_utc='2026-09-21T22:17:24Z',
                       memory_profile=HEADROOM_MEMORY_PROFILE, rss_limit_bytes=80 * 1024**3,
                       original_rss_limit_bytes=old, arm_unit='arm.service',
                       arm_started_utc=tracked['started_utc'], old_controller_unit='old.service',
                       watchdog_unit='axiom-ycsb-native-calibration-bftree-watch80-abcd1234.service',
                       **{k: v for k, v in tracked.items() if k not in ('unit', 'started_utc')})
        return receipt, root, plan, spec, tracked

    def test_bound_headroom_keeps_other_guards(self):
        validate_receipt(*self.fixtures())
        rss = 80 * 1024**3
        self.assertIsNone(campaign.budget_problem(70 * 1024**3, 0, 10**15, 10**15, rss))
        self.assertIn('80.0 GiB', campaign.budget_problem(rss + 1, 0, 10**15, 10**15, rss))
        self.assertIn('swapped', campaign.budget_problem(0, 1, 10**15, 10**15, rss))
        self.assertIn('NVMe1', campaign.budget_problem(0, 0, 1, 10**15, rss))
        self.assertIn('root', campaign.budget_problem(0, 0, 10**15, 1, rss))

    def test_reject_replacement_unauthorized_ceiling_and_policy(self):
        for which, key, value in ((0, 'rss_limit_bytes', 96 * 1024**3),
                                  (0, 'requested_utc', '2026-09-21T20:00:00Z'),
                                  (0, 'scope', 'stop_database'),
                                  (0, 'ycsb_pid', '999'),
                                  (4, 'service_start_ticks', '999'),
                                  (4, 'unit', 'replacement.service'),
                                  (3, 'buffer_bytes', 128 * 1024**3),
                                  (3, 'wal_enabled', True),
                                  (2, 'order', ['A', 'B'])):
            args = list(copy.deepcopy(self.fixtures()))
            args[which][key] = value
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                validate_receipt(*args)

    def test_post_exit_override_accepts_only_successful_native_and_old_ceiling_failure(self):
        receipt = self.fixtures()[0]
        timing = f'Exit status: 0\nMaximum resident set size (kbytes): {70 * 1024**2}\n'
        tracked = dict(state='FAILED', native_exit='0',
                       error="RuntimeError('process RSS/HWM exceeded budget')")
        result, reason = terminal_result(tracked, timing, 'BFTREE_STATS reads=1 errors=0\n', receipt)
        self.assertEqual(reason, 'SUPERSEDED_RSS_POLICY_CHECK')
        self.assertEqual(result['hwm_kib'], 70 * 1024**2)
        for change, changed_time, text in (({'native_exit': '1'}, timing, 'BFTREE_STATS '),
                                          ({'error': "RuntimeError('other failure')"}, timing, 'BFTREE_STATS '),
                                          ({}, timing.replace('Exit status: 0', 'Exit status: 1'), 'BFTREE_STATS '),
                                          ({}, timing.replace(str(70 * 1024**2), str(81 * 1024**2)), 'BFTREE_STATS '),
                                          ({}, timing.replace(str(70 * 1024**2), str(65 * 1024**2)), 'BFTREE_STATS '),
                                          ({}, timing, 'panicked at foo\nBFTREE_STATS '),
                                          ({}, timing, 'no completion marker')):
            with self.subTest(change=change, timing=changed_time, text=text), self.assertRaises(RuntimeError):
                terminal_result(dict(tracked, **change), changed_time, text, receipt)

    def test_post_exit_original_success_still_works(self):
        receipt = self.fixtures()[0]
        timing = f'Exit status: 0\nMaximum resident set size (kbytes): {65 * 1024**2}\n'
        tracked = dict(state='EXITED', native_exit='0', validation='PASS', exit='0')
        _, reason = terminal_result(tracked, timing, 'BFTREE_STATS reads=1 errors=0\n', receipt)
        self.assertEqual(reason, 'PASS_ORIGINAL_CEILING')


if __name__ == '__main__':
    unittest.main()
