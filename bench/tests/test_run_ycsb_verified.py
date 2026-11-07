"""Runner invariants without opening a device or launching a benchmark."""
import json
from contextlib import ExitStack
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_ycsb_verified as runner


class PlanTests(unittest.TestCase):
    def test_explicit_changes_preserve_other_arguments(self):
        original = ['ycsb', '-load', '-run', '-threads', '32', '-P', 'workload',
                    '-p', 'recordcount=1000000000', '-p', 'axiom.dbpath=old',
                    '-p', 'axiom.storage_namespace=old', '-p', 'axiom.lsm_k=8']
        updated = runner.replace_properties(original, {
            'axiom.dbpath': '/new', 'axiom.storage_namespace': 'axiom-new',
            'axiom.expected_configuration': 'AXIOM_CONFIG wal=enabled lsm_k=8'})
        self.assertEqual(updated[:9], original[:9])
        self.assertEqual(updated[9:15], ['-p', 'axiom.dbpath=/new', '-p',
            'axiom.storage_namespace=axiom-new', '-p', 'axiom.lsm_k=8'])
        self.assertEqual(updated[15:], ['-p',
            'axiom.expected_configuration=AXIOM_CONFIG wal=enabled lsm_k=8'])
        self.assertEqual(original[10], 'axiom.dbpath=old')

    def test_duplicate_changed_property_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'duplicate property'):
            runner.replace_properties(['ycsb', '-p', 'recordcount=1', '-p',
                                       'recordcount=2'], {'recordcount': 3})

    def test_read_counters_are_required_and_every_report_must_pass(self):
        good = '[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0'
        runner.check_counters(good + '\n' + good)
        for text in ('no counters', good + '\n' + good.replace('get_error=0', 'get_error=1'),
                     good + '\nFATAL: corruption'):
            with self.subTest(text=text), self.assertRaises(RuntimeError):
                runner.check_counters(text)


class NativeLifecycleTests(unittest.TestCase):
    def test_sampler_failure_terminates_and_reaps_the_started_child(self):
        with tempfile.TemporaryDirectory() as directory:
            child = mock.Mock(pid=123, returncode=None)
            child.poll.return_value = None
            observer = SimpleNamespace(process_sample=mock.Mock(side_effect=RuntimeError('sample failed')))
            with mock.patch.object(runner.subprocess, 'Popen', return_value=child), \
                 self.assertRaisesRegex(RuntimeError, 'sample failed'):
                runner.run_native(Path(directory), ['fake'], {}, observer)
            child.terminate.assert_called_once_with()
            child.wait.assert_called_once_with(timeout=30)
            child.kill.assert_not_called()
            self.assertFalse((Path(directory) / 'native-result.json').exists())

    def test_unresponsive_child_is_killed_and_reaped(self):
        with tempfile.TemporaryDirectory() as directory:
            child = mock.Mock(pid=123, returncode=None)
            child.poll.return_value = None
            child.wait.side_effect = [subprocess.TimeoutExpired('fake', 30), 0]
            observer = SimpleNamespace(process_sample=mock.Mock(side_effect=RuntimeError('sample failed')))
            with mock.patch.object(runner.subprocess, 'Popen', return_value=child), \
                 self.assertRaisesRegex(RuntimeError, 'sample failed'):
                runner.run_native(Path(directory), ['fake'], {}, observer)
            child.terminate.assert_called_once_with()
            child.kill.assert_called_once_with()
            self.assertEqual(child.wait.call_count, 2)


class ControllerTests(unittest.TestCase):
    def test_wrong_service_cgroup_is_rejected_before_device_access(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            arguments = ['runner', '--build', str(root / 'build'), '--baseline-plan', str(root / 'plan'),
                         '--out', str(root / 'out'), '--namespace', 'axiom-test',
                         '--formatter-manifest', str(root / 'formatter.json'),
                         '--unit', 'axiom-ycsb-eval-static-test.service', '--lock', str(root / 'lock')]
            with mock.patch.object(sys, 'argv', arguments), \
                 mock.patch.object(runner, 'load_module'), \
                 mock.patch.object(runner.subprocess, 'check_output', return_value='123\n'), \
                 mock.patch.object(Path, 'read_text', side_effect=['self cgroup', 'different cgroup']), \
                 mock.patch.object(runner.build_ycsb_verified, 'verify') as verify, \
                 self.assertRaisesRegex(RuntimeError, 'outside the named service cgroup'):
                runner.main()
            verify.assert_not_called()
            self.assertFalse((root / 'out' / 'tracked-service.status').exists())

    def exercise_controller(self, *, restore_failure=False, cleanup_failure=False,
                            native_failure=False, status_failure=False):
        with tempfile.TemporaryDirectory() as directory, ExitStack() as patches:
            root = Path(directory)
            build, baseline, packet = root / 'build', root / 'baseline', root / 'out'
            build.mkdir(); baseline.mkdir()
            binary, helper = build / 'ycsb', build / 'namespace-delete'
            binary.write_bytes(b'binary'); helper.write_bytes(b'helper')
            (build / 'build-manifest.json').write_text(json.dumps({'binaries': {
                'ycsb': {'path': str(binary)}, 'namespace-delete': {'path': str(helper)}}}))
            props = baseline / 'workload.properties'; props.write_text('readproportion=1\n')
            formatter = root / 'formatter.json'; formatter.write_text('{}')
            expected = 'AXIOM_CONFIG wal=enabled lsm_k=8'
            plan = {'argv': ['old-ycsb', '-load', '-run', '-P', str(props)],
                    'properties_sha256': runner.digest(props), 'expected_configuration': expected,
                    'records': 100, 'operations': 10, 'environment': {},
                    'headroom': {'minimum_free_bytes': 1}}
            (baseline / 'plan.json').write_text(json.dumps(plan))
            metrics = {'exit_status': 0, 'errors': [], 'effective_configuration': expected,
                       'phases': {'load': {'operations': 100}, 'run': {'operations': 10}}}
            observer = SimpleNamespace(DEVICE='/fake/device', SERIAL='serial', CAPACITY=10000)
            summarizer = SimpleNamespace(kv=lambda path: metrics)
            arguments = ['runner', '--build', str(build), '--baseline-plan', str(baseline / 'plan.json'),
                         '--out', str(packet), '--namespace', 'axiom-test',
                         '--formatter-manifest', str(formatter),
                         '--unit', 'axiom-ycsb-eval-static-test.service', '--lock', str(root / 'lock')]
            original_read_text, original_stat = Path.read_text, os.stat
            def read_text(path, *args, **kwargs):
                if str(path) in ('/proc/self/cgroup', '/proc/123/cgroup'):
                    return 'same cgroup'
                if str(path) == '/sys/class/block/nvme2n1/device/serial':
                    return 'serial'
                return original_read_text(path, *args, **kwargs)
            def device_stat(path, *args, **kwargs):
                if str(path) == '/fake/device':
                    return SimpleNamespace(st_uid=0, st_gid=6, st_mode=stat.S_IFBLK | 0o660)
                return original_stat(path, *args, **kwargs)
            calls = []
            phases = []
            status_during_reset = []
            def execute(argv, **kwargs):
                calls.append(argv)
                return SimpleNamespace(returncode=1 if restore_failure and '0:6' in argv else 0)
            def native(path, argv, env, observe, prefix=''):
                if native_failure and not prefix:
                    raise RuntimeError('native failed after reap')
                (path / (prefix + 'run.log')).write_text(
                    '[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0\n'
                    'Run operations(ops): 10000\n')
            def reset(path, phase, *args):
                phases.append(phase)
                status_during_reset.append(json.loads((path / 'run-status.json').read_text())['state'])
                if phase == 'post-run' and cleanup_failure:
                    raise RuntimeError('post-run format failed')
                return {'nodes': {'.': {'id': 1, 'directory': True, 'size': 0, 'allocations': []}},
                        'info': {'data_start_bytes': 0}, 'allocated_bytes': 0}
            original_save = runner.save
            failed_status = False
            def save(path, value):
                nonlocal failed_status
                if (status_failure and not failed_status and path.name == 'run-status.json'
                        and value.get('phase') == 'post-run-reset'):
                    failed_status = True
                    raise OSError('injected post-run status write failure')
                return original_save(path, value)
            for target, attribute, replacement in (
                (sys, 'argv', arguments), (Path, 'read_text', read_text), (runner.os, 'stat', device_stat),
                (runner, 'run_native', native), (runner, 'save', save),
                (runner.raw_pool_lifecycle, 'reset_pool', reset),
            ):
                patches.enter_context(mock.patch.object(target, attribute, replacement))
            patches.enter_context(mock.patch.object(runner, 'load_module', side_effect=[observer, summarizer]))
            patches.enter_context(mock.patch.object(runner.subprocess, 'check_output', return_value='123\n'))
            patches.enter_context(mock.patch.object(runner.subprocess, 'run', side_effect=execute))
            patches.enter_context(mock.patch.object(runner.build_ycsb_verified, 'verify'))
            patches.enter_context(mock.patch.object(runner.raw_pool_lifecycle, 'verify_formatter'))
            if restore_failure or cleanup_failure or native_failure or status_failure:
                with self.assertRaises(RuntimeError):
                    runner.main()
            else:
                runner.main()
            summary = json.loads((packet / 'summary.json').read_text()) if (packet / 'summary.json').exists() else None
            status = json.loads((packet / 'run-status.json').read_text())
            self.assertEqual(phases, ['pre-run', 'post-run'])
            self.assertNotIn('PASS', status_during_reset)
            self.assertIn(['sudo', '-n', 'chown', '0:6', '/fake/device'], calls)
            self.assertIn(['sudo', '-n', 'chmod', '660', '/fake/device'], calls)
            expected = 'FAILED' if restore_failure or cleanup_failure or native_failure or status_failure else 'PASS'
            self.assertEqual(status['state'], expected)
            if summary is not None:
                self.assertEqual(summary['state'], expected)
            return summary, status

    def test_permission_restore_failure_cannot_leave_a_pass_summary(self):
        summary, _ = self.exercise_controller(restore_failure=True)
        self.assertEqual(summary['permission_restore'], 'FAILED')

    def test_cleanup_failure_cannot_leave_a_pass_summary(self):
        summary, status = self.exercise_controller(cleanup_failure=True)
        self.assertEqual(summary['cleanup'], 'FAILED')
        self.assertEqual(status['permission_restore'], 'PASS')

    def test_failed_native_still_clears_pool_and_restores_permissions(self):
        summary, status = self.exercise_controller(native_failure=True)
        self.assertIsNone(summary)
        self.assertEqual(status['pool_reset'], 'PASS')
        self.assertEqual(status['permission_restore'], 'PASS')

    def test_status_write_failure_cannot_bypass_reset_or_permission_restore(self):
        _, status = self.exercise_controller(status_failure=True)
        self.assertEqual(status['pool_reset'], 'PASS')
        self.assertEqual(status['permission_restore'], 'PASS')

    def test_pass_only_after_both_resets_and_permission_restore(self):
        summary, status = self.exercise_controller()
        self.assertEqual(summary['cleanup'], 'PASS')
        self.assertEqual(status['phase'], 'complete')


if __name__ == '__main__':
    unittest.main()
