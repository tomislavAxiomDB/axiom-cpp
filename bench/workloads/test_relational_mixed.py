"""Failure guards exercised against a completed native mixed fixture."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

from validate_relational_mixed import validate


class MixedValidationTests(unittest.TestCase):
    rows = None

    def check(self, change=None):
        rows = copy.deepcopy(self.rows)
        if change:
            change(rows)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'output.jsonl'
            path.write_text(''.join(json.dumps(r) + '\n' for r in rows))
            return validate(path)

    def test_native_fixture_passes(self):
        self.assertEqual(self.check()['status'], 'PASS')

    def test_declared_transaction_pool_must_match(self):
        def change(rows):
            config = next(r for r in rows if r['event'] == 'config')
            config['mixed_profile']['transaction_callers'] = config['transaction_callers'] + 1
        with self.assertRaisesRegex(ValueError, 'transaction pool differs'):
            self.check(change)

    def test_invalid_declared_transaction_pool(self):
        for value in (0, -1, True, 1.5):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'invalid declared'):
                self.check(lambda rows: next(r for r in rows if r['event'] == 'config')
                           ['mixed_profile'].update(transaction_callers=value))

    def test_warmup_outcomes_cannot_be_discarded(self):
        def change(rows):
            done = rows[-1]
            warm = next(r for r in rows if r.get('phase') == 'mixed-warmup')
            done['payments'] -= warm['by_type']['payment']['committed']
        with self.assertRaisesRegex(ValueError, 'warm-up/measurement totals'):
            self.check(change)

    def test_history_reuse_is_rejected(self):
        def change(rows):
            next(r for r in rows if r['event'] == 'history-check')['histories'] -= 1
        with self.assertRaisesRegex(ValueError, 'history rows lost or reused'):
            self.check(change)

    def test_intervening_flush_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'unexpected pause/flush'):
            self.check(lambda rows: rows.insert(-1, {'event': 'maintenance', 'phase': 'warmup-flush'}))

    def test_final_partial_interval_cannot_be_lost(self):
        def change(rows):
            sample = next(r for r in reversed(rows) if r['event'] == 'mixed-sample')
            sample['stages'][1]['payment']['attempts'] -= 1
        with self.assertRaisesRegex(ValueError, 'final sampling interval lost|decreasing live counter'):
            self.check(change)


if __name__ == '__main__':
    MixedValidationTests.rows = [json.loads(line) for line in Path(sys.argv.pop(1)).read_text().splitlines()]
    unittest.main()
