#!/usr/bin/env python3
"""No-service regression tests for tuning guard boundaries and stop identity."""
import pathlib
import unittest
from unittest.mock import patch

import guard_bftree as guard


class GuardTests(unittest.TestCase):
    def test_boundaries_and_no_kernel_cache_cap(self):
        values = dict(VmHWM=guard.RSS_LIMIT, VmSwap=0,
                      disk_free_bytes=guard.DISK_RESERVE,
                      root_free_bytes=guard.ROOT_RESERVE, cgroup_current_bytes=2**50)
        self.assertIsNone(guard.problem(values))
        for key, value, word in (('VmHWM', guard.RSS_LIMIT + 1, 'RSS'),
                ('VmSwap', 4096, 'swapped'), ('disk_free_bytes', guard.DISK_RESERVE - 1, 'NVMe1'),
                ('root_free_bytes', guard.ROOT_RESERVE - 1, 'root')):
            with self.subTest(key=key):
                self.assertIn(word, guard.problem(dict(values, **{key: value})))

    def test_exact_stop_identity(self):
        root = pathlib.Path('/home/ubuntu/exact-tuning')
        spec = dict(unit='expected.service')
        tracked = dict(unit='expected.service', service_pid='123', service_start_ticks='456',
                       started_utc='2026-09-21T16:00:00Z')
        live = dict(ActiveState='active', MainPID='123')
        with patch.object(guard, 'ticks', return_value='456'):
            result = guard.stop_request(root, spec, tracked, live, 'RSS', {})
            self.assertEqual(result['service_pid'], 123)
            self.assertEqual(result['status_file'], str(root / 'tracked-service.status'))
            for wrong in (dict(live, MainPID='999'), dict(live, ActiveState='inactive')):
                with self.assertRaises(RuntimeError):
                    guard.stop_request(root, spec, tracked, wrong, 'RSS', {})
        with patch.object(guard, 'ticks', return_value='457'), self.assertRaises(RuntimeError):
            guard.stop_request(root, spec, tracked, live, 'RSS', {})


if __name__ == '__main__':
    unittest.main()
