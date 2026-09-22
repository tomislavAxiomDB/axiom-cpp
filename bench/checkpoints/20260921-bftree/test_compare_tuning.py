import unittest
from compare_tuning import device_interval, interpolate


class InterpolationTests(unittest.TestCase):
    def test_matches_counts_not_elapsed_time(self):
        points = [(0, 0, 100), (100, 10, 110), (150, 20, 120)]
        self.assertEqual(interpolate(points, 125), (15, 115))
        self.assertEqual(interpolate(points, 100), (10, 110))
        self.assertIsNone(interpolate(points, 200))

    def test_flat_heartbeat_is_not_a_division_by_zero(self):
        self.assertEqual(interpolate([(0, 0), (0, 10), (100, 20)], 50), (15,))

    def test_device_counters_are_normalized_to_sample_interval(self):
        before = dict.fromkeys(('unix_us', 'dev_reads', 'dev_writes', 'dev_read_ms',
                                'dev_write_ms', 'dev_io_ms', 'dev_weighted_io_ms'), 0)
        after = dict(unix_us=2000000, dev_reads=1000, dev_writes=500,
                     dev_read_ms=500, dev_write_ms=1000, dev_io_ms=1500,
                     dev_weighted_io_ms=6000)
        result = device_interval(before, after)
        self.assertEqual(result['interval_device_read_iops'], 500)
        self.assertEqual(result['interval_device_write_iops'], 250)
        self.assertEqual(result['interval_device_avg_queue_depth'], 3)
        self.assertEqual(result['interval_device_busy_fraction'], .75)
        self.assertEqual(result['interval_device_read_await_ms'], .5)
        self.assertEqual(result['interval_device_write_await_ms'], 2)
        after['dev_reads'] = 0
        self.assertIsNone(device_interval(before, after)['interval_device_read_await_ms'])
        after['unix_us'] = 0
        with self.assertRaises(ValueError):
            device_interval(before, after)


if __name__ == '__main__':
    unittest.main()
