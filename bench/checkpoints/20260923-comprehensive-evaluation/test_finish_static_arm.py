#!/usr/bin/env python3
import copy
import pathlib
import tempfile
import unittest

from finish_static_arm import (check_report_inputs, foreground_arm, immutable,
                               remaining_control_arm)


class StaticReportTests(unittest.TestCase):
    def fixture(self):
        return (dict(workload='M1', records=5_000_000_000, operations=1_000_000_000, sharing=True),
                dict(validation='PASS', workload='M1',
                     metrics={'Run operations(ops)': 1_000_000_000},
                     cache_contract={'mode': 'pipeline-sharing'},
                     mixed_logical_counts=dict(READ=500_000_000, UPDATE=200_000_000,
                         INSERT=100_000_000, READMODIFYWRITE=100_000_000, SCAN=100_000_000),
                     workload_calls=dict(READ=600_000_000, UPDATE=300_000_000,
                         INSERT=100_000_000, SCAN=100_000_000)))

    def test_logical_counts_are_distinct_from_engine_calls(self):
        arm, analysis = self.fixture()
        check_report_inputs(arm, analysis)
        bad = copy.deepcopy(analysis)
        bad['mixed_logical_counts']['READMODIFYWRITE'] += 1
        with self.assertRaisesRegex(RuntimeError, 'mixed logical counts'):
            check_report_inputs(arm, bad)
        bad = copy.deepcopy(analysis)
        bad['workload_calls']['UPDATE'] -= 1
        with self.assertRaisesRegex(RuntimeError, 'mixed engine calls'):
            check_report_inputs(arm, bad)

    def test_qualification_is_not_promoted_to_5b_result(self):
        arm, analysis = self.fixture()
        arm['records'] = 10_000_000
        with self.assertRaisesRegex(RuntimeError, 'qualification is not a 5B result'):
            check_report_inputs(arm, analysis)

    def test_cache_off_must_be_explicit(self):
        arm, analysis = self.fixture()
        arm['sharing'] = False
        with self.assertRaisesRegex(RuntimeError, 'wrong cache mode'):
            check_report_inputs(arm, analysis)
        analysis['cache_contract']['mode'] = 'fixed'
        check_report_inputs(arm, analysis)

    def test_failed_result_and_wrong_count_rejected(self):
        arm, analysis = self.fixture()
        analysis['validation'] = 'FAIL'
        with self.assertRaisesRegex(RuntimeError, 'unvalidated'):
            check_report_inputs(arm, analysis)
        analysis['validation'] = 'PASS'
        analysis['metrics']['Run operations(ops)'] = 20_000_000
        with self.assertRaisesRegex(RuntimeError, 'wrong logical operation count'):
            check_report_inputs(arm, analysis)

    def test_existing_derived_evidence_is_never_overwritten(self):
        with tempfile.TemporaryDirectory(prefix='axiom-static-report-test-') as temporary:
            path = pathlib.Path(temporary) / 'result.json'
            immutable(path, b'original')
            immutable(path, b'original')
            with self.assertRaisesRegex(RuntimeError, 'derived artifact changed'):
                immutable(path, b'changed')
            self.assertEqual(path.read_bytes(), b'original')

    def test_foreground_candidate_identity_is_not_a_qualification_or_control(self):
        root = pathlib.Path('/fixture/full')
        config = dict(root=str(root), candidate='foreground-byte-folds',
            qualification_only=False, records=5_000_000_000, operations=1_000_000_000)
        self.assertEqual(foreground_arm(root, 'M1-on', config), self.fixture()[0])
        for field, value in (('root', '/fixture/other'), ('candidate', 'other'),
                             ('qualification_only', True), ('records', 10_000_000),
                             ('operations', 20_000_000)):
            with self.subTest(field=field):
                with self.assertRaisesRegex(RuntimeError, 'wrong/full-scale candidate identity'):
                    foreground_arm(root, 'M1-on', dict(config, **{field: value}))
        with self.assertRaisesRegex(RuntimeError, 'wrong/full-scale candidate identity'):
            foreground_arm(root, 'M1-off', config)

    def controls_fixture(self):
        import remaining_controls_campaign as controls
        root = pathlib.Path('/fixture/controls')
        config = dict(root=str(root), arms=copy.deepcopy(controls.ARMS),
            profiles=copy.deepcopy(controls.PROFILES), controls={
                'M1-off': str(controls.MODERN),
                'E-off': str(controls.EF / 'E'), 'F-off': str(controls.EF / 'F')})
        return root, config, controls

    def test_remaining_controls_bind_the_exact_matched_build(self):
        root, config, controls = self.controls_fixture()
        for name in ('M1-off', 'E-off', 'F-off'):
            with self.subTest(name=name):
                arm, sha, reference = remaining_control_arm(root, name, config)
                self.assertEqual(arm, controls.ARMS[name])
                self.assertEqual(sha, controls.PROFILES[arm['profile']]['sha'])
                self.assertEqual(str(reference), config['controls'][name])
                self.assertFalse(arm['sharing'])

    def test_remaining_qualification_and_on_arm_are_rejected(self):
        root, config, _ = self.controls_fixture()
        for name in ('qualify-M1-off', 'M1-on'):
            with self.assertRaisesRegex(RuntimeError, 'not a full remaining'):
                remaining_control_arm(root, name, config)

    def test_changed_control_profile_or_reference_is_rejected(self):
        root, config, _ = self.controls_fixture()
        for kind in ('root', 'arms', 'profiles', 'controls'):
            bad = copy.deepcopy(config)
            if kind == 'root':
                bad['root'] = '/different'
            elif kind == 'arms':
                bad['arms']['M1-off']['sharing'] = True
            elif kind == 'profiles':
                bad['profiles']['foreground']['sha'] = 'unknown'
            else:
                bad['controls']['M1-off'] = '/wrong/reference'
            with self.subTest(kind=kind), self.assertRaises(RuntimeError):
                remaining_control_arm(root, 'M1-off', bad)


if __name__ == '__main__':
    unittest.main()
