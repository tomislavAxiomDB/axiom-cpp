"""Deterministic catalog guard tests with fake reads/time; no device access."""
import ast
import inspect
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from catalog_guard import make_idle_catalog


SERIAL = 'expected-serial'
pathlib = None
reader = None


def catalog():
    assert pathlib.Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() == SERIAL
    assert pathlib.Path('/sys/class/block/nvme2n1/inflight').read_text().split() == ['0', '0']
    data = reader()
    assert data['valid']
    return data


class FakeClock:
    def __init__(self):
        self.now = 0.0
        self.sleeps = []

    def monotonic(self):
        return self.now

    def sleep(self, duration):
        self.sleeps.append(duration)
        self.now += duration


class CatalogGuardTests(unittest.TestCase):
    def setUp(self):
        global pathlib, reader
        self.clock = FakeClock()
        self.outer = Mock(return_value='0 0')
        self.serial = Mock(return_value=SERIAL)
        self.inner = Mock(return_value='0 0')
        self.data = {'valid': True, 'nodes': {'retained': {'size': 12}}}
        reader = self.reader = Mock(return_value=self.data)
        paths = {
            '/sys/class/block/nvme2n1/device/serial': self.serial,
            '/sys/class/block/nvme2n1/inflight': self.inner,
        }
        pathlib = SimpleNamespace(Path=lambda name: SimpleNamespace(read_text=paths[name]))

    def guarded(self):
        return make_idle_catalog(catalog, read_inflight=self.outer,
                                 monotonic=self.clock.monotonic, sleep=self.clock.sleep)

    def test_idle_reads_once(self):
        self.assertIs(self.guarded()(), self.data)
        self.assertEqual(self.reader.call_count, 1)
        self.assertEqual(self.clock.sleeps, [])

    def test_zero_before_busy_at_entry_then_success(self):
        self.inner.side_effect = ['1 0', '0 0']
        self.assertIs(self.guarded()(), self.data)
        self.assertEqual(self.outer.call_count, 2)
        self.assertEqual(self.serial.call_count, 2)
        self.assertEqual(self.inner.call_count, 2)
        self.assertEqual(self.reader.call_count, 1)
        self.assertEqual(self.clock.sleeps, [0.01])

    def test_initial_busy_then_success(self):
        self.outer.side_effect = ['1 0', '0 1', '0 0']
        self.assertIs(self.guarded()(), self.data)
        self.assertEqual(self.serial.call_count, 1)
        self.assertEqual(self.clock.now, 0.02)

    def test_outer_busy_timeout(self):
        self.outer.return_value = '1 0'
        with self.assertRaisesRegex(TimeoutError, 'device did not become idle'):
            self.guarded()()
        self.assertEqual(self.clock.now, 30)
        self.serial.assert_not_called()
        self.reader.assert_not_called()

    def test_slow_outer_read_cannot_start_catalog_after_deadline(self):
        def slow_read():
            self.clock.now = 30
            return '0 0'
        self.outer.side_effect = slow_read
        with self.assertRaises(TimeoutError):
            self.guarded()()
        self.serial.assert_not_called()
        self.reader.assert_not_called()

    def test_initial_busy_and_entry_races_share_one_deadline(self):
        attempts = []
        self.outer.side_effect = lambda: '1 0' if self.clock.now < 12 else '0 0'
        self.inner.side_effect = lambda: attempts.append(self.clock.now) or '0 1'
        with self.assertRaisesRegex(TimeoutError, 'device did not become idle'):
            self.guarded()()
        self.assertEqual(self.clock.now, 30)
        self.assertTrue(attempts)
        self.assertGreaterEqual(min(attempts), 12)
        self.assertLess(max(attempts), 30)
        self.assertTrue(all(0 < delay <= 0.01 for delay in self.clock.sleeps))
        self.reader.assert_not_called()

    def test_serial_assertion_propagates(self):
        self.serial.return_value = 'wrong-device'
        with self.assertRaises(AssertionError):
            self.guarded()()
        self.assertEqual(self.serial.call_count, 1)
        self.inner.assert_not_called()
        self.reader.assert_not_called()
        self.assertEqual(self.clock.sleeps, [])

    def test_later_blank_catalog_assertion_propagates(self):
        self.reader.return_value = {'valid': False}
        with self.assertRaises(AssertionError):
            self.guarded()()
        self.assertEqual(self.reader.call_count, 1)
        self.assertEqual(self.clock.sleeps, [])

    def test_nested_blank_parser_assertion_propagates(self):
        failure = AssertionError()
        self.reader.side_effect = failure
        with self.assertRaises(AssertionError) as caught:
            self.guarded()()
        self.assertIs(caught.exception, failure)
        self.assertEqual(self.reader.call_count, 1)
        self.assertEqual(self.clock.sleeps, [])

    def test_entry_read_nested_assertion_propagates(self):
        failure = AssertionError()
        self.inner.side_effect = failure
        with self.assertRaises(AssertionError) as caught:
            self.guarded()()
        self.assertIs(caught.exception, failure)
        self.assertEqual(self.inner.call_count, 1)
        self.reader.assert_not_called()
        self.assertEqual(self.clock.sleeps, [])

    def test_ordinary_read_and_parser_errors_propagate(self):
        for target in (self.outer, self.serial, self.inner, self.reader):
            with self.subTest(target=target):
                failure = ValueError('read or parse error')
                target.side_effect = failure
                with self.assertRaises(ValueError) as caught:
                    self.guarded()()
                self.assertIs(caught.exception, failure)
                self.assertEqual(self.clock.sleeps, [])
                target.side_effect = None

    def test_benchmark_and_deletion_are_not_repeated(self):
        guarded = self.guarded()
        self.inner.side_effect = ['0 0', '1 0', '0 0']
        benchmark = Mock()
        deletion = Mock()
        # Model the caller boundary: only the read is in the helper's loop.
        benchmark()
        guarded()
        deletion()
        guarded()
        benchmark.assert_called_once_with()
        deletion.assert_called_once_with()
        self.assertEqual(self.reader.call_count, 2)
        self.assertEqual(self.inner.call_count, 3)

    def test_unexpected_function_shapes_refused_before_reads(self):
        lines, first = inspect.getsourcelines(catalog)
        original = ''.join(lines)
        variants = [
            original.replace('def catalog():', 'def catalog(arg):'),
            original.replace('def catalog():', '@decorator\ndef catalog():'),
            original.replace("== SERIAL", "!= SERIAL"),
            original.replace("== ['0', '0']", "== ['0', '0']; reader()"),
            original.replace('return data', 'yield data'),
        ]
        for source in variants:
            with self.subTest(source=source), patch('catalog_guard.inspect.getsourcelines',
                                                   return_value=(source.splitlines(True), first)):
                with self.assertRaises(ValueError):
                    self.guarded()
        self.outer.assert_not_called()
        self.serial.assert_not_called()
        self.reader.assert_not_called()

    def test_missing_source_propagates_before_reads(self):
        with patch('catalog_guard.inspect.getsourcelines', side_effect=OSError('missing source')):
            with self.assertRaisesRegex(OSError, 'missing source'):
                self.guarded()
        self.outer.assert_not_called()

    def test_wrapped_or_mismatched_source_refused(self):
        with patch.object(catalog, '__wrapped__', catalog, create=True):
            with self.assertRaises(ValueError):
                self.guarded()
        lines, first = inspect.getsourcelines(catalog)
        with patch('catalog_guard.inspect.getsourcelines', return_value=(lines, first + 1)):
            with self.assertRaises(ValueError):
                self.guarded()
        self.outer.assert_not_called()
        self.reader.assert_not_called()

    def test_historical_catalog_source_shape_without_executing_it(self):
        source_path = Path(__file__).resolve().parents[2] / 'run_relational_durable_v22.py'
        source = source_path.read_text()
        tree = ast.parse(source)
        function = next(node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name == 'catalog')
        # Compile only the function definition. No imports, module startup, or
        # observer call occurs; all globals are deliberate access tripwires.
        namespace = {'__name__': 'fake_historical_observer'}
        exec(compile(ast.Module(body=[function], type_ignores=[]), str(source_path), 'exec'), namespace)
        guarded = make_idle_catalog(namespace['catalog'], read_inflight=self.outer,
                                    monotonic=self.clock.monotonic, sleep=self.clock.sleep)
        self.assertTrue(callable(guarded))
        self.outer.assert_not_called()
        self.reader.assert_not_called()

    def test_runner_only_binds_guard_without_wrapping_other_work(self):
        directory = Path(__file__).resolve().parent
        before = ast.parse((directory / 'prior-reviewed-catalog-guard/run_arm.py').read_text())
        after = ast.parse((directory / 'run_arm.py').read_text())
        added_import = ast.parse('from catalog_guard import make_idle_catalog').body[0]
        added_binding = ast.parse('lifecycle.idle_catalog = make_idle_catalog(lifecycle.observe.catalog)').body[0]
        expected = [ast.dump(added_import), ast.dump(added_binding)]
        removed = []

        class RemoveGuardBinding(ast.NodeTransformer):
            def visit(self, node):
                signature = ast.dump(node)
                if signature in expected:
                    removed.append(signature)
                    return None
                return super().visit(node)

        restored = RemoveGuardBinding().visit(after)
        self.assertCountEqual(removed, expected)
        self.assertEqual(ast.dump(restored), ast.dump(before))


if __name__ == '__main__':
    unittest.main(verbosity=2)
