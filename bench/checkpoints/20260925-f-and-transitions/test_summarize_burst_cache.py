import unittest
from summarize_burst_cache import FULL_LOAN, window


class Windows(unittest.TestCase):
    def test_boundary_and_full_loan(self):
        rows = [dict(unix_us=t*1000000, loan_bytes=loan, reclaims=n, reclaim_ns=n*10)
                for t, loan, n in [(19,FULL_LOAN,2),(21,0,3),(25,FULL_LOAN,4),(28,123,4),(30,0,5)]]
        result = window(rows, 20000000, 30000000)
        self.assertEqual(result['sample_count'], 3)
        self.assertEqual(result['sampled_min_loan_bytes'], 0)
        self.assertEqual(result['first_full_loan_seconds'], 5)
        self.assertEqual(result['preceding_sample_reclaim_count_delta'], 2)
        self.assertEqual(result['preceding_sample_reclaim_ns_delta'], 20)
        self.assertEqual(result['begin_preceding_sample_gap_us'], 1000000)
        self.assertEqual(result['end_preceding_sample_gap_us'], 2000000)

    def test_no_observed_full_loan(self):
        rows = [dict(unix_us=t, loan_bytes=0, reclaims=0, reclaim_ns=0) for t in (0,2,3)]
        self.assertIsNone(window(rows, 1, 4)['first_full_loan_seconds'])
        with self.assertRaises(ValueError):
            window(rows, 0, 4)


if __name__ == '__main__':
    unittest.main()
