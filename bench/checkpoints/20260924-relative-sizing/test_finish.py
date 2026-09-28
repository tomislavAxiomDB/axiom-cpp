import pathlib
import unittest
from unittest import mock
import finish


class ReportGuards(unittest.TestCase):
    def test_analysis_explicit_cache_mode(self):
        root = pathlib.Path('/candidate')
        for sharing in (False, True):
            with mock.patch.object(finish.reports.compare_fold_policy, 'analyze') as analyze:
                finish.analyze_candidate(root, dict(sharing=sharing))
                analyze.assert_called_once_with(root, allow_elastic=sharing)

    def test_full_identity(self):
        root = pathlib.Path('/candidate')
        good = dict(root=str(root), candidate='relative-sizing', qualification_only=False,
            records=5_000_000_000, operations=1_000_000_000, sharing=False,
            binary_sha256='0' * 64, unit='axiom-ycsb-eval-static-sizing-5b-test.service')
        finish.candidate_identity(root, good)
        for field, value in [('root', '/wrong'), ('candidate', 'foreground-byte-folds'),
            ('qualification_only', True), ('records', 10_000_000), ('operations', 20_000_000),
            ('sharing', 'true'), ('sharing', None), ('binary_sha256', ''), ('unit', 'other.service')]:
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                finish.candidate_identity(root, dict(good, **{field: value}))
        finish.candidate_identity(root, dict(good, sharing=True))

    def test_matching_sharing_reference(self):
        for sharing, baseline in [(False, finish.BASELINE), (True, finish.BASELINE_ON)]:
            arm, actual = finish.comparison_inputs({'sharing':sharing})
            self.assertIs(arm['sharing'], sharing)
            self.assertEqual(actual, baseline)
            self.assertEqual(arm['records'], 5000000000)
            self.assertEqual(arm['operations'], 1000000000)
        self.assertIs(finish.ARM['sharing'], False)
        arm, reference = finish.comparison_inputs(dict(sharing=True, revision='scan-pressure-v4'))
        self.assertIs(arm['sharing'], True)
        self.assertEqual(reference, finish.BASELINE_V3_ON)
        arm, reference = finish.comparison_inputs(dict(sharing=True, revision='all-tier-growth-v5'))
        self.assertIs(arm['sharing'], True)
        self.assertEqual(reference, finish.BASELINE_V3_ON)
        for value in (None, 'true', 'false', 0, 1):
            with self.assertRaises(RuntimeError): finish.comparison_inputs({'sharing':value})

    def test_population_validation(self):
        good = dict(matches_routing=True, reconstructed_records=250, routing=dict(entries=250))
        finish.validate_geometry(dict(final_non_l0=[good]))
        for tiers in [[], [dict(good, matches_routing=False)],
                      [dict(good, reconstructed_records=350)]]:
            with self.assertRaises(RuntimeError):
                finish.validate_geometry(dict(final_non_l0=tiers))


if __name__ == '__main__':
    unittest.main()
