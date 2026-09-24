#!/usr/bin/env python3
import pathlib
import tempfile
import unittest

from scan_window import analyze, summarize


class ScanWindowTests(unittest.TestCase):
    def fixture(self):
        first = dict(unix_us='1000000', scans='10', items='500', runs='170', pages='200',
            waves='10', errors='0', scan_io_bytes='409600', cmp_read_bytes='1048576',
            cmp_write_bytes='2097152', tiers='3,2,1')
        last = dict(unix_us='3000000', scans='20', items='1000', runs='250', pages='290',
            waves='20', errors='0', scan_io_bytes='737280', cmp_read_bytes='3145728',
            cmp_write_bytes='6291456', tiers='2,1,1')
        return first, last

    def test_cumulative_counters_become_interval_not_lifetime_means(self):
        first, last = self.fixture()
        result = summarize(first, last)
        self.assertEqual(result['runs_per_scan'], 8)
        self.assertEqual(result['pages_per_scan'], 9)
        self.assertEqual(result['returned_rows_per_scan'], 50)
        self.assertEqual(result['physical_scan_pages_per_scan'], 8)
        self.assertEqual(result['compaction_read_MiB_s'], 1)
        self.assertEqual(result['compaction_write_MiB_s'], 2)
        self.assertEqual(result['tiers'], '2,1,1')

    def test_idle_and_counter_reset(self):
        first, last = self.fixture()
        idle = dict(first, unix_us=last['unix_us'])
        self.assertIsNone(summarize(first, idle)['runs_per_scan'])
        with self.assertRaisesRegex(ValueError, 'counter epoch'):
            summarize(first, dict(last, scans='0'))
        with self.assertRaisesRegex(ValueError, 'nonpositive'):
            summarize(first, first)

    def test_ending_boundary_and_partial_last_line(self):
        first, last = self.fixture()
        future = dict(last, unix_us='9000000')
        with tempfile.TemporaryDirectory(prefix='axiom-scan-window-test-') as name:
            path = pathlib.Path(name) / 'samples.tsv'
            path.write_text('\t'.join(first) + '\n' + ''.join(
                '\t'.join(row.values()) + '\n' for row in (first, last, future)) + '9999999\t20')
            result = analyze(path, ending_us=4000000)
            self.assertEqual(result['end_unix_us'], 3000000)
            self.assertEqual(result['runs_per_scan'], 8)


if __name__ == '__main__':
    unittest.main()
