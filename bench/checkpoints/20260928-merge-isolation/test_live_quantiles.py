#!/usr/bin/env python3
"""Small read-only reporting tests; these never access a benchmark process."""
import unittest
from matched_progress import p99_bounds


class LiveQuantilesTest(unittest.TestCase):
    def histogram(self, bins, count=None):
        return dict(latency_log2_us=bins, count=sum(bins.values()) if count is None else count)

    def test_boundary_uses_ceil_rank(self):
        self.assertEqual(p99_bounds(self.histogram({'1': 99, '8': 1}))['ceil_us_bounds'], [1, 1])
        self.assertEqual(p99_bounds(self.histogram({'1': 98, '8': 2}))['ceil_us_bounds'], [128, 255])

    def test_empty(self):
        self.assertIsNone(p99_bounds(self.histogram({}))['ceil_us_bounds'])

    def test_concurrent_counter_difference_is_visible(self):
        result = p99_bounds(self.histogram({'9': 100}, 99))
        self.assertEqual(result['counter_difference'], -1)
        self.assertEqual(result['ceil_us_bounds'], [256, 511])

    def test_invalid_or_overflowed_histogram_is_rejected(self):
        for h in (self.histogram({'0': 1}), self.histogram({'1': -1}),
                  dict(self.histogram({'1': 1}), histogram_overflow=1)):
            with self.assertRaises(AssertionError):
                p99_bounds(h)


if __name__ == '__main__':
    unittest.main()
