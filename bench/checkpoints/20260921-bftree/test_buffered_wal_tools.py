#!/usr/bin/env python3
"""Focused tests for the new cache observer and gated launch selection."""
import pathlib
import tempfile
import unittest
from unittest.mock import patch
import run_bftree
from sample_bftree_memory import file_cache


class BufferedWalTests(unittest.TestCase):
    def test_cachestat_without_payload_reads(self):
        with tempfile.TemporaryDirectory(prefix='bftree-memory-unit-') as directory:
            database = pathlib.Path(directory) / 'database'
            with database.with_suffix('.wal').open('xb') as stream:
                stream.write(b'x' * 8192)
                stream.flush()
            rows = file_cache(database)
            self.assertEqual(set(rows), {'wal'})
            self.assertEqual(rows['wal']['size'], 8192)
            self.assertEqual(rows['wal']['res'], 8192)
            self.assertLessEqual(rows['wal']['dirty'], 8192)
            self.assertLessEqual(rows['wal']['writeback'], 8192)

    def test_absent_files(self):
        with tempfile.TemporaryDirectory(prefix='bftree-memory-unit-') as directory:
            self.assertEqual(file_cache(pathlib.Path(directory) / 'database'), {})

    def test_bad_configuration_fails_before_io(self):
        for kw in ({'wal_backend': 'none'}, {'data_backend': 'Std'}, {'clients': 0}, {'min_record': 3},
                   {'min_record': 143}, {'max_record': 141}, {'max_record': 2049},
                   {'page_bytes': 8192}, {'page_bytes': 32768, 'min_record': 4},
                   {'diagnostic_pair_bytes': 33}, {'diagnostic_pair_bytes': 32},
                   {'wal_enabled': 'false'}, {'wal_enabled': False, 'wal_backend': 'StdDirect'},
                   {'preallocate_bytes': -1}, {'preallocate_bytes': 1}, {'preallocate_bytes': 4096},
                   {'preallocate_bytes': 2**63}, {'preallocate_bytes': True}):
            with self.subTest(kw=kw), patch.object(run_bftree, 'digest', side_effect=AssertionError('unexpected I/O')):
                with self.assertRaises(RuntimeError):
                    run_bftree.prepare('pilot', None, **kw)

    def test_gate_buffer_bounds_fail_before_io(self):
        for capacity in (0, True, 3145729, 222 * 1024**3):
            with self.subTest(capacity=capacity), patch.object(run_bftree, 'digest',
                    side_effect=AssertionError('unexpected I/O')):
                with self.assertRaisesRegex(RuntimeError, 'correctness-gate buffer'):
                    run_bftree.prepare('gate', None, gate_buffer_bytes=capacity)
        with patch.object(run_bftree, 'digest', side_effect=AssertionError('unexpected I/O')):
            with self.assertRaisesRegex(RuntimeError, 'only for correctness'):
                run_bftree.prepare('pilot', None, gate_buffer_bytes=3145728)

    def test_diagnostic_bounds_fail_before_io(self):
        with patch.object(run_bftree, 'digest', side_effect=AssertionError('unexpected I/O')):
            with self.assertRaisesRegex(RuntimeError, 'record-size bounds'):
                run_bftree.prepare('screen', None, diagnostic_pair_bytes=32, min_record=142)


if __name__ == '__main__':
    unittest.main()
