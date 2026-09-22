#!/usr/bin/env python3
"""Offline prerequisite tests: no compilation, engine execution or device I/O."""
import copy
import pathlib
import unittest
from unittest import mock

from build_wiredtiger import (PREDECESSOR_UNIT, PYTHON_PACKAGE, PYTHON_PACKAGE_SHA,
                             engine_configuration, python_dependency, quiet_predecessor,
                             validate_locking_configuration)
from queue_leanstore_build import WT_UNIT, WT_PID, WT_TICKS, predecessor_ready
from build_leanstore import SOURCE_PACKAGES, check_source_dependencies
import splinter_after_failed_e as continuation


class PythonBuildDependencyTests(unittest.TestCase):
    def test_private_headers_do_not_enable_python_bindings(self):
        paths = [pathlib.Path('/fixture', name) for name in ('source', 'build', 'sdk', 'headers')]
        flags = engine_configuration(*paths)
        self.assertIn('-DPython3_INCLUDE_DIR=/fixture/headers/usr/include/python3.14', flags)
        self.assertIn('-DENABLE_PYTHON=OFF', flags)
        self.assertIn('-DCMAKE_INSTALL_PREFIX=/fixture/sdk', flags)

    def test_header_archive_is_pinned_before_extraction(self):
        packet = pathlib.Path('/fixture/dependencies')
        with mock.patch('build_wiredtiger.digest', return_value=PYTHON_PACKAGE_SHA) as digest:
            self.assertEqual(python_dependency(packet), packet / PYTHON_PACKAGE)
            digest.assert_called_once_with(packet / PYTHON_PACKAGE)
        with mock.patch('build_wiredtiger.digest', return_value='0' * 64):
            with self.assertRaisesRegex(RuntimeError, 'package hash mismatch'):
                python_dependency(packet)


class NativeLockingConfigurationTests(unittest.TestCase):
    def test_only_native_locking_option_changes(self):
        paths = [pathlib.Path('/fixture', name) for name in ('source', 'build', 'sdk', 'headers')]
        baseline = engine_configuration(*paths)
        adaptive = engine_configuration(*paths, 'pthread_adaptive')
        self.assertEqual([arg for arg in baseline if not arg.startswith('-DSPINLOCK_TYPE:STRING=')],
                         [arg for arg in adaptive if not arg.startswith('-DSPINLOCK_TYPE:STRING=')])
        self.assertIn('-DSPINLOCK_TYPE:STRING=pthread', baseline)
        self.assertIn('-DSPINLOCK_TYPE:STRING=pthread_adaptive', adaptive)
        for bad in ('gcc', '', 'pthread_adaptive;extra=1', None):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                engine_configuration(*paths, bad)

    def test_actual_cache_and_header_must_match(self):
        for adaptive in (False, True):
            kind = 'pthread_adaptive' if adaptive else 'pthread'
            symbol = 'SPINLOCK_PTHREAD_MUTEX_ADAPTIVE' if adaptive else 'SPINLOCK_PTHREAD_MUTEX'
            lines = ['CMAKE_BUILD_TYPE:STRING=Release', 'HAVE_DIAGNOSTIC:STRING=OFF',
                     'SPINLOCK_TYPE:STRING=' + kind, 'SPINLOCK_GCC:INTERNAL=OFF',
                     'SPINLOCK_PTHREAD_MUTEX:INTERNAL=' + ('OFF' if adaptive else 'ON'),
                     'SPINLOCK_PTHREAD_MUTEX_ADAPTIVE:INTERNAL=' + ('ON' if adaptive else 'OFF')]
            header = '#define SPINLOCK_TYPE ' + symbol
            validate_locking_configuration('\n'.join(lines), header, kind)
            for i in range(len(lines)):
                with self.subTest(kind=kind, omitted=lines[i]), self.assertRaises(RuntimeError):
                    validate_locking_configuration('\n'.join(lines[:i] + lines[i+1:]), header, kind)
            for bad_header in ('', '#define SPINLOCK_TYPE SPINLOCK_GCC', '// ' + header):
                with self.subTest(kind=kind, header=bad_header), self.assertRaises(RuntimeError):
                    validate_locking_configuration('\n'.join(lines), bad_header, kind)


class LeanSourceDependencyTests(unittest.TestCase):
    def test_both_source_archives_must_match(self):
        packet = pathlib.Path('/fixture/dependencies')
        with mock.patch('build_leanstore.digest', side_effect=lambda path: SOURCE_PACKAGES[path.name]) as digest:
            check_source_dependencies(packet)
            self.assertEqual(digest.call_count, 2)
        for bad_name in SOURCE_PACKAGES:
            with mock.patch('build_leanstore.digest', side_effect=lambda path:
                            '0' * 64 if path.name == bad_name else SOURCE_PACKAGES[path.name]):
                with self.assertRaisesRegex(RuntimeError, 'source dependency hash mismatch'):
                    check_source_dependencies(packet)


class QuietPredecessorTests(unittest.TestCase):
    def setUp(self):
        self.state = {"state": "COMPLETE", "completed": {
            letter: {"validation": "PASS"} for letter in "ABCDEF"}}
        self.plan = {"unit": PREDECESSOR_UNIT, "order": list("ABCDEF"),
                     "cache_mib": 5120, "run_clients": 96}
        self.unit = {"ActiveState": "inactive", "MainPID": "0"}

    def check(self, **changes):
        args = dict(state=self.state, plan=self.plan, unit=self.unit, pid_present=False)
        args.update(changes)
        return quiet_predecessor(**args)

    def test_exact_success(self):
        self.check()

    def test_incomplete_or_failed(self):
        for status in ("RUNNING", "FAILED", "CANCELLED", "PREPARING", ""):
            state = copy.deepcopy(self.state)
            state["state"] = status
            with self.subTest(status=status), self.assertRaises(RuntimeError):
                self.check(state=state)

    def test_every_arm_required_and_valid(self):
        for letter in "ABCDEF":
            for change in ("missing", "failed"):
                state = copy.deepcopy(self.state)
                if change == "missing":
                    del state["completed"][letter]
                else:
                    state["completed"][letter]["validation"] = "FAIL"
                with self.subTest(arm=letter, change=change), self.assertRaises(RuntimeError):
                    self.check(state=state)

    def test_exact_campaign_required(self):
        for key, value in (("unit", "some-other.service"), ("order", list("BCDEF")),
                           ("cache_mib", 6144), ("run_clients", 40)):
            plan = dict(self.plan, **{key: value})
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                self.check(plan=plan)

    def test_all_process_exit_checks_required(self):
        for unit, pid in ((dict(self.unit), True),
                          ({"ActiveState": "active", "MainPID": "0"}, False),
                          ({"ActiveState": "inactive", "MainPID": "1234"}, False)):
            with self.subTest(unit=unit, pid=pid), self.assertRaises(RuntimeError):
                self.check(unit=unit, pid_present=pid)


class NativeQueueTests(unittest.TestCase):
    def setUp(self):
        self.status = {"unit": WT_UNIT, "pid": WT_PID, "start_ticks": WT_TICKS,
                       "state": "COMPLETE_BUILD_AND_BINDING_GATES_ONLY"}
        self.unit = {"ActiveState": "inactive", "MainPID": "0"}

    def test_success_only_after_exit(self):
        self.assertTrue(predecessor_ready(self.status, self.unit, False))
        self.assertFalse(predecessor_ready(self.status, self.unit, True))
        self.assertFalse(predecessor_ready(self.status, {"ActiveState": "active", "MainPID": "0"}, False))

    def test_waiting_is_not_ready(self):
        for state in ("WAITING_FOR_SPLINTER_5G_COMPLETION", "BUILDING_AND_QUALIFYING_WIREDTIGER"):
            status = dict(self.status, state=state)
            self.assertFalse(predecessor_ready(status, self.unit, False))

    def test_failed_or_replaced_is_rejected(self):
        for key, value in (("state", "FAILED"), ("pid", WT_PID + 1),
                           ("start_ticks", "1"), ("unit", "another.service")):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                predecessor_ready(dict(self.status, **{key: value}), self.unit, False)


class AuthorizedContinuationTests(unittest.TestCase):
    def test_requires_exact_failure_and_finished_f(self):
        original = dict(state='HALTED', active_arm='E', controller_pid=3987638,
                        completed={letter: {} for letter in 'ABCD'})
        observer = dict(state='COMPLETE_WITH_FAILED_E', unit=continuation.UNIT,
                        pid=continuation.PID, start_ticks=continuation.TICKS, failed_arm='E')
        unit = dict(ActiveState='inactive', MainPID='0')
        self.assertTrue(continuation.ready(original, observer, unit, False))
        self.assertFalse(continuation.ready(original, observer, unit, True))
        self.assertFalse(continuation.ready(original, dict(observer, state='WAITING_FOR_F_COMPLETION'), None, True))
        for change in (dict(state='FAILED'), dict(pid=1), dict(start_ticks='1'), dict(failed_arm='F')):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                continuation.ready(original, dict(observer, **change), unit, False)
        for change in (dict(state='COMPLETE'), dict(active_arm='F'), dict(controller_pid=1), dict(completed={})):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                continuation.ready(dict(original, **change), observer, unit, False)


if __name__ == "__main__":
    unittest.main()
