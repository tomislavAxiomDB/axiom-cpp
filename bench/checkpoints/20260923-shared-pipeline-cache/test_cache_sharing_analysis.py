#!/usr/bin/env python3
import unittest

from analyze_cache_sharing import point_read_metrics


class PointReadMetricsTests(unittest.TestCase):
    def test_scan_only_does_not_invent_point_read_ratio(self):
        result = point_read_metrics({'gets': '0', 'page_reads': '0'}, {'SCAN': 190, 'INSERT': 10})
        self.assertEqual(result, dict(total_read_calls=0, memtable_hit_fraction=None,
                                      physical_pages_per_read=None))

    def test_f_uses_get_calls_not_total_calls_or_rmw_updates(self):
        result = point_read_metrics({'gets': '60', 'page_reads': '57'}, {'READ': 100, 'UPDATE': 50})
        self.assertEqual(result['total_read_calls'], 100)
        self.assertAlmostEqual(result['memtable_hit_fraction'], .4)
        self.assertAlmostEqual(result['physical_pages_per_read'], .57)


if __name__ == '__main__':
    unittest.main()
