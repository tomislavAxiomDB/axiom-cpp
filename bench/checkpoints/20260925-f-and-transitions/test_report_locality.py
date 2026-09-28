import unittest
import report_locality as report


class Recovery(unittest.TestCase):
    def test_declared_windows_and_recovery(self):
        points = []
        total = 0
        for second in range(301):
            if second:
                total += 50 if second <= 20 else 100
            points.append(dict(elapsed_us=second*1000000, slots=[{},
                dict(logical={'READ': dict(count=total, latency_log2_us={'8': total})})]))
        schedule = [dict(slot=1, begin_us=0, end_us=300000000)]
        p = report.describe(points, schedule)[0]
        self.assertEqual(p['windows'][0]['tx_s'], 50)
        self.assertEqual(p['endpoint']['tx_s'], 100)
        self.assertEqual(p['recovery_window_start_seconds'], 20)
        self.assertEqual(p['recovery_confirmed_seconds'], 50)
        self.assertEqual(p['endpoint_10s_cv'], 0)
        self.assertEqual(p['windows'][0]['p999_coarse_us'], {'lower_us': 127, 'upper_us': 255})

    def test_nonpositive_sample_window_rejected(self):
        with self.assertRaises(ValueError):
            report.window([dict(elapsed_us=0, slots=[{}, dict(logical={})])], 1, 0, 10000000)


if __name__ == '__main__':
    unittest.main()
