import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_range_move_compaction_verified as runner


class RawLifecycle(unittest.TestCase):
    def args(self, root):
        return SimpleNamespace(raw_device='/dev/nvme2n1', fixture=False,
            db_parent=Path('/axiom-range-move-raw'), minimum_free_bytes=800000000000,
            formatter_manifest=root / 'formatter.json')

    def test_representative_directory_and_wrong_device_are_rejected(self):
        args = self.args(Path('/unused'))
        runner.validate_storage(args)
        args.raw_device = None
        with self.assertRaisesRegex(RuntimeError, 'require raw'):
            runner.validate_storage(args)
        args.raw_device = '/dev/nvme1n1'
        with self.assertRaisesRegex(RuntimeError, 'require raw'):
            runner.validate_storage(args)
        args.fixture = True
        with self.assertRaisesRegex(RuntimeError, 'wrong raw'):
            runner.validate_storage(args)

    def exercise_failure(self, native_error=False, cleanup_error=False):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); args = self.args(root); packet = root / 'arm'
            phases = []; commands = []; native_calls = []
            original_stat = os.stat
            def stat(path, *a, **kw):
                if str(path) == args.raw_device:
                    return SimpleNamespace(st_uid=0, st_gid=6, st_mode=0o60660)
                return original_stat(path, *a, **kw)
            def reset(packet, phase, *unused):
                phases.append(phase)
                if phase == 'post-run' and cleanup_error:
                    raise OSError('injected cleanup failure')
                if phase == 'post-run':
                    (packet / 'catalog-before-post-run-reset.json').write_text('{"nodes":{".":{}}}\n')
                return {'info': {'data_start_bytes': 269484032}, 'allocated_bytes': 0}
            def native(*a, **kw):
                native_calls.append(True)
                if native_error:
                    raise RuntimeError('injected native failure')
                return {'state': 'VERIFIED'}
            def command(argv, **kw):
                commands.append(argv)
                return SimpleNamespace(returncode=0)
            with mock.patch.object(runner.os, 'stat', side_effect=stat), \
                 mock.patch.object(runner.raw_pool_lifecycle, 'reset_pool', side_effect=reset), \
                 mock.patch.object(runner, 'run_arm', side_effect=native), \
                 mock.patch.object(runner.subprocess, 'run', side_effect=command):
                with self.assertRaisesRegex(RuntimeError, 'native failure' if native_error else 'raw cleanup'):
                    runner.run_raw_arm({}, args, packet, args.db_parent / 'fixture', object(),
                        SimpleNamespace(CAPACITY=2199023255552))
            self.assertEqual(native_calls, [True])
            self.assertEqual(phases, ['pre-run', 'post-run'])
            self.assertEqual(commands[-2:], [
                ['sudo', '-n', 'chown', '0:6', '/dev/nvme2n1'],
                ['sudo', '-n', 'chmod', '660', '/dev/nvme2n1']])
            self.assertIn('"state": "FAILED"', (packet / 'raw-lifecycle.json').read_text())
            if native_error:
                self.assertIn('"pool_reset": "PASS"', (packet / 'raw-lifecycle.json').read_text())

    def test_native_failure_still_resets_device_and_restores_permissions(self):
        self.exercise_failure(native_error=True)

    def test_cleanup_failure_still_restores_permissions_and_rejects_result(self):
        self.exercise_failure(cleanup_error=True)


if __name__ == '__main__':
    unittest.main()
