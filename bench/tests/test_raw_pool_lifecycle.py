"""Raw reset geometry and command bounds without touching a block device."""
import copy
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import raw_pool_lifecycle as raw


def empty_catalog():
    return {'info': {'capacity_bytes': 2_199_023_255_552, 'bank_bytes': 134_217_728,
                    'data_start_bytes': 269_484_032, 'unit_bytes': 1_048_576,
                    'unit_count': 2_096_895, 'epoch': 1, 'applied_frames': 1,
                    'active_bank': 0, 'valid_bank_heads': [True, False]},
            'nodes': {'.': {'id': 1, 'size': 0, 'directory': True, 'allocations': []}},
            'allocated_bytes': 0}


class RawPoolTests(unittest.TestCase):
    def test_post_format_probe_must_release_before_guard_passes(self):
        state = {}
        with mock.patch.object(raw, 'check_device', side_effect=[
                raw.DeviceOpenUsersError('open pid 123'), 'identity']) as check, \
             mock.patch.object(raw.builder, 'write_json'), \
             mock.patch.object(raw.time, 'sleep') as sleep:
            self.assertEqual(raw.wait_after_format(None, None, [], state, None), 'identity')
            self.assertEqual(check.call_count, 2)
            self.assertEqual(len(state['post_format_open_users']), 1)
            sleep.assert_called_once_with(0.05)

    def test_post_format_persistent_user_and_unrelated_failures_reject(self):
        with mock.patch.object(raw, 'check_device', side_effect=raw.DeviceOpenUsersError('busy')), \
             mock.patch.object(raw.builder, 'write_json'), \
             mock.patch.object(raw.time, 'monotonic', side_effect=[0, 31]), \
             mock.patch.object(raw.time, 'sleep') as sleep:
            with self.assertRaises(raw.DeviceOpenUsersError):
                raw.wait_after_format(None, None, [], {}, None)
            sleep.assert_not_called()
        with mock.patch.object(raw, 'check_device', side_effect=RuntimeError('wrong identity')) as check, \
             mock.patch.object(raw.time, 'sleep') as sleep:
            with self.assertRaisesRegex(RuntimeError, 'wrong identity'):
                raw.wait_after_format(None, None, [], {}, None)
            check.assert_called_once()
            sleep.assert_not_called()

    def test_fresh_catalog_requires_geometry_epoch_and_only_empty_root(self):
        raw.verify_empty_catalog(empty_catalog())
        for field, value in [('capacity_bytes', 3_750_000_000_000), ('epoch', 2),
                             ('applied_frames', 2), ('active_bank', 1),
                             ('valid_bank_heads', [True, True])]:
            catalog = empty_catalog()
            catalog['info'][field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                raw.verify_empty_catalog(catalog)
        dirty = empty_catalog()
        dirty['nodes']['previous-run'] = copy.deepcopy(dirty['nodes']['.'])
        with self.assertRaisesRegex(RuntimeError, 'not empty'):
            raw.verify_empty_catalog(dirty)

    def test_artifacts_on_raw_device_are_rejected_even_for_new_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'not-created' / 'report.json'
            with self.assertRaisesRegex(RuntimeError, 'artifact or log path'):
                raw.outside_device([path], os.stat(directory).st_dev)

    def test_reset_discards_whole_physical_device_but_formats_two_tib(self):
        with tempfile.TemporaryDirectory() as directory:
            packet = Path(directory)
            lock_path = packet / 'lock'
            manifest_path = packet / 'formatter.json'
            manifest_path.write_text('{}')
            manifest = {'binary': {'path': '/qualified/formatter'},
                        'source': {'path': '/qualified/source'},
                        'parent_build_manifest': {'path': '/qualified/build-manifest.json'},
                        'inputs': []}
            identity = SimpleNamespace(st_uid=os.getuid(), st_gid=6,
                                       st_mode=stat.S_IFBLK | 0o600)
            with lock_path.open('a') as lock, \
                 mock.patch.object(raw, 'LOCK_PATH', lock_path), \
                 mock.patch.object(raw, 'verify_formatter', return_value=manifest), \
                 mock.patch.object(raw, 'check_device', return_value=identity), \
                 mock.patch.object(raw, '_catalog', return_value=empty_catalog()), \
                 mock.patch.object(raw.subprocess, 'run') as run:
                raw.reset_pool(packet, 'pre-run', None, manifest_path, lock)
                self.assertEqual([call.args[0] for call in run.call_args_list], [
                    ['sudo', '-n', 'blkdiscard', '--offset', '0', '--length',
                     '3750000000000', '/dev/nvme2n1'],
                    ['sudo', '-n', '/qualified/formatter', 'format-raw', '/dev/nvme2n1',
                     '--confirm-destroy=/dev/nvme2n1', '--capacity-bytes=2199023255552']])
                receipt = json.loads((packet / 'raw-reset-pre-run.json').read_text())
                self.assertEqual(receipt['state'], 'PASS')
                self.assertTrue(receipt['empty_catalog_verified'])
                with self.assertRaisesRegex(RuntimeError, 'already attempted'):
                    raw.reset_pool(packet, 'pre-run', None, manifest_path, lock)
                self.assertEqual(run.call_count, 2)


if __name__ == '__main__':
    unittest.main()
