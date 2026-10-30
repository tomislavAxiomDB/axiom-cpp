"""An intended memory cap must be enforced before any representative load."""
from pathlib import Path
import tempfile
import unittest

from run_representative import verify_memory_allowance


class MemoryAllowance(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.group = Path(self.directory.name)
        self.plan = {'engine': 'postgresql', 'memory_allowance': 'bounded-postgresql-v1',
                     'memory_max_bytes': 1024, 'memory_swap_max_bytes': 0}
        # Tiny synthetic files exercise the launch guard, not a benchmark profile.
        for name, value in {'memory.max': '1024', 'memory.high': 'max', 'memory.swap.max': '0'}.items():
            (self.group / name).write_text(value)

    def test_declared_cap_is_enforced(self):
        self.assertEqual(verify_memory_allowance(self.plan, self.group)['memory.max'], '1024')

    def test_missing_wrong_or_throttled_limit_is_rejected(self):
        for name, value in [('memory.max', 'max'), ('memory.max', '2048'),
                            ('memory.high', '512'), ('memory.swap.max', 'max')]:
            with self.subTest(name=name, value=value):
                path = self.group / name
                original = path.read_text()
                path.write_text(value)
                with self.assertRaises(AssertionError):
                    verify_memory_allowance(self.plan, self.group)
                path.write_text(original)

    def test_invalid_plan_or_wrong_engine_is_rejected(self):
        for change in ({'engine': 'axiom'}, {'memory_max_bytes': 0},
                       {'memory_max_bytes': -1}, {'memory_max_bytes': True},
                       {'memory_max_bytes': 2**63}, {'memory_swap_max_bytes': 1024},
                       {'memory_allowance': 'unknown'}):
            with self.subTest(change=change), self.assertRaises(AssertionError):
                verify_memory_allowance(dict(self.plan, **change), self.group)

    def test_original_unlimited_profile_remains_strict(self):
        plan = {'memory_allowance': 'existing-unlimited'}
        with self.assertRaises(AssertionError):
            verify_memory_allowance(plan, self.group)
        (self.group / 'memory.max').write_text('max')
        verify_memory_allowance(plan, self.group)


if __name__ == '__main__':
    unittest.main()
