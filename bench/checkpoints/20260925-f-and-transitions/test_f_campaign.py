#!/usr/bin/env python3
"""Offline guards: no benchmark, storage mutation or service launch."""
import json
import unittest
import f_campaign as f


class Guards(unittest.TestCase):
    def test_cache_verifier_schemas(self):
        on = dict(validation='PASS', sharing_exercised=True, charged_peak_loan_bytes=4096)
        off = dict(validation='PASS', sharing_enabled=False, sharing_exercised=False, charged_peak_loan_bytes=0)
        f.check_cache_mode(on, True)
        f.check_cache_mode(off, False)
        for report, mode in ((off, True), (on, False), (dict(on, validation='FAIL'), True),
                             (dict(on, charged_peak_loan_bytes=0), True)):
            with self.assertRaises(RuntimeError):
                f.check_cache_mode(report, mode)

    def test_only_cache_mode_differs(self):
        off, on = f.arm('F-off'), f.arm('F-on')
        self.assertFalse(off.pop('sharing'))
        self.assertTrue(on.pop('sharing'))
        self.assertEqual(off, on)
        with self.assertRaises(RuntimeError):
            f.arm('E-off')

    def test_exact_runner_change(self):
        original = (f.INITIAL / 'runner.sh').read_text()
        new = f.runner_text()
        self.assertEqual(original, new.replace(
            '[[ $workload == F ]] || fail unrequested-workload',
            '[[ $workload == M1 || $workload == E ]] || fail unrequested-workload'))
        f.command('bash', '-n', '-c', new)

    def test_f_calls(self):
        f.check_f_calls({'READ': 1000, 'UPDATE': 498}, 1000)
        for calls in ({'READ': 999, 'UPDATE': 500}, {'READ': 1000},
                      {'READ': 1000, 'UPDATE': 500, 'SCAN': 1}):
            with self.assertRaises(RuntimeError):
                f.check_f_calls(calls, 1000)
        archived = f.pathlib.Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs/F/summary.json')
        f.check_f_calls(json.loads(archived.read_text())['workload_calls'], 1_000_000_000)

    def test_close_boundary(self):
        boundary = '[axiom-write-stalls] phase=foreground'
        self.assertEqual(f.close_check.close_observation('[scan-fold-policy]\n' + boundary +
            '\n[optional-compaction-io] completed=1')['optional_admissions_after_close'], 0)
        self.assertEqual(f.close_check.close_observation(boundary +
            '\n[scan-fold-policy]')['optional_admissions_after_close'], 1)
        for text in ('', boundary + '\n' + boundary):
            with self.assertRaises(RuntimeError):
                f.close_check.close_observation(text)


if __name__ == '__main__':
    unittest.main()
