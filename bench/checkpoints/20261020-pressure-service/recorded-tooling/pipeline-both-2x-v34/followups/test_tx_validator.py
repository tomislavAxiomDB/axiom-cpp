#!/usr/bin/env python3
"""Synthetic diagnostics only: no native process, database, or device access."""
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.dont_write_bytecode = True
import validate_tx_output as adapter

KINDS = ('new-order', 'payment', 'order-status', 'delivery', 'stock-level')


def diagnostic(profile):
    """A complete small synthetic result satisfying the unchanged validators."""
    config = deepcopy(profile['engines']['axiom'])
    config.update(event='config', profile=profile['profile'], engine='axiom',
                  engine_config=deepcopy(profile['engines']['axiom']),
                  driver='relational-mixed-v1', public_api=True, tpc_c_compliant=False,
                  warehouses=1, districts=1, customers=1, items=1, initial_orders=1,
                  lines=1, records=9, secondary_index_entries=1, table_rows=8,
                  target_records=9, writers=16, read_callers=96, transaction_callers=96,
                  queries=1, phase_seconds=2,
                  mixed_profile={'profile': 'relational-mixed-v1', 'warmup_seconds': 1,
                                 'measurement_seconds': 2, 'sample_seconds': 1,
                                 'transaction_callers': 96,
                                 'weights': dict(zip(KINDS, (45, 43, 4, 4, 4)))})
    rows = [config, {'event': 'phase', 'phase': 'load', 'calls': 9, 'records': 9,
                     'latency': {'count': 9}, 'caller_calls': [9] + [0] * 15,
                     'callers': 16}]
    sums = ('attempts', 'committed', 'conflicts', 'empty_deliveries', 'payment_cents',
            'record_reads', 'record_writes_attempted', 'records_scanned')
    for phase, seconds in [('mixed-warmup', 1), ('mixed-measurement', 2)]:
        by_type = {}
        for kind in KINDS:
            by_type[kind] = dict(attempts=1, committed=1, conflicts=0, empty_deliveries=0,
                                 payment_cents=7 if kind == 'payment' else 0,
                                 record_reads=1, record_writes_attempted=1, records_scanned=1,
                                 latency_attempts={'count': 1}, latency_committed={'count': 1},
                                 attempts_s=1 / seconds, committed_s=1 / seconds)
        stage = {key: sum(value[key] for value in by_type.values()) for key in sums}
        stage.update(event='phase', phase=phase, seconds=seconds,
                     measurement='aggregate-closed-loop', callers=96,
                     caller_attempts=[5] + [0] * 95, by_type=by_type,
                     latency_attempts={'count': 5}, latency_committed={'count': 5},
                     attempts_s=5 / seconds, committed_s=5 / seconds)
        rows.append(stage)
    rows.append(dict(event='mixed-begin', callers=96, begin_monotonic_ns=0,
                     warmup_end_monotonic_ns=10**9, measurement_end_monotonic_ns=3 * 10**9))
    for timestamp, count in [(500000000, 0), (3000000000, 1)]:
        rows.append({'event': 'mixed-sample', 'monotonic_ns': timestamp,
                     'stages': [{kind: {'attempts': count, 'committed': count, 'latency_ns': count}
                                 for kind in KINDS} for _ in range(2)]})
    rows.extend({'event': 'validation', 'stage': stage, 'status': 'PASS',
                 'allocated_orders': 2, 'payment_cents': 14}
                for stage in ('loaded', 'updated', 'reopened'))
    rows.extend({'event': 'maintenance', 'phase': phase}
                for phase in ('open', 'load-flush', 'close', 'reopen', 'final-close'))
    rows.extend([{'event': 'resources'}, {'event': 'complete', 'status': 'PASS',
                 'new_orders': 2, 'payments': 2, 'payment_cents': 14,
                 'delivered_orders': 2, 'peak_rss_kib': 1}])
    return rows


class ValidatorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.baseline = json.loads(adapter.BASELINE.read_text())
        cls.profile = deepcopy(cls.baseline)
        for key, (_, value) in adapter.CAPACITIES.items():
            cls.profile['engines']['axiom'][key] = value
        paths = [adapter.BASELINE, *(adapter.SOURCE / name for name in
                 ('snapshot_profile.py', 'snapshot_production_profile.json',
                  'validate_relational.py', 'validate_relational_mixed.py'))]
        cls.hashes = {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in paths}

    def run_rows(self, rows, hashes=None):
        with tempfile.TemporaryDirectory(prefix='v34-tx-validator-test-') as directory:
            path = Path(directory) / 'synthetic.jsonl'
            path.write_text(''.join(json.dumps(row) + '\n' for row in rows))
            return adapter.validate_bound(path, self.profile, self.hashes if hashes is None else hashes)

    def test_exact_two_changes_accepted_and_inputs_unmodified(self):
        before = deepcopy(self.baseline)
        result = adapter.bind_profile(self.profile, self.baseline)
        self.assertEqual(result, self.profile)
        self.assertEqual(self.baseline, before)
        self.assertIsNot(result, self.profile)
        self.assertEqual(self.run_rows(diagnostic(self.profile))['status'], 'PASS')

    def test_old_capacity_or_other_profile_drift_rejected(self):
        changes = [(field, old) for field, (old, _) in adapter.CAPACITIES.items()]
        changes += [('cache_bytes', 131072), ('transaction_sync', False),
                    ('memtable_bytes', float(1275068416))]
        for field, value in changes:
            with self.subTest(field=field, value=value):
                candidate = deepcopy(self.profile)
                candidate['engines']['axiom'][field] = value
                with self.assertRaisesRegex(ValueError, 'exactly the two approved'):
                    adapter.bind_profile(candidate, self.baseline)

    def test_effective_capacities_and_other_config_still_checked(self):
        for field, value in [('memtable_bytes', 637534208), ('write_buffer_bytes', 11960320),
                             ('flush_threads', 16)]:
            with self.subTest(field=field):
                rows = diagnostic(self.profile)
                rows[0][field] = rows[0]['engine_config'][field] = value
                with self.assertRaisesRegex(RuntimeError, 'effective configuration drift'):
                    self.run_rows(rows)

    def test_sync_and_wal_contract_still_checked(self):
        for field, value, message in [('transaction_sync', False, 'transaction durability'),
                                       ('wal', 'off', 'durable commits require WAL')]:
            with self.subTest(field=field):
                rows = diagnostic(self.profile)
                rows[0][field] = rows[0]['engine_config'][field] = value
                with self.assertRaisesRegex(ValueError, message):
                    self.run_rows(rows)
        with self.assertRaisesRegex(ValueError, 'requires --durable-transactions'):
            adapter.validate('/not-opened', durable_transactions=False)

    def test_model_and_reopen_checks_still_checked(self):
        rows = diagnostic(self.profile)
        rows = [row for row in rows if row.get('stage') != 'reopened']
        with self.assertRaisesRegex(ValueError, 'model/reopen coverage'):
            self.run_rows(rows)
        rows = diagnostic(self.profile)
        next(row for row in rows if row.get('stage') == 'reopened')['payment_cents'] = 13
        with self.assertRaisesRegex(ValueError, 'stored aggregates'):
            self.run_rows(rows)

    def test_all_frozen_inputs_pinned(self):
        for path in self.hashes:
            with self.subTest(path=path):
                hashes = dict(self.hashes, **{path: '0' * 64})
                with self.assertRaisesRegex(ValueError, 'input hash mismatch'):
                    self.run_rows(diagnostic(self.profile), hashes)

    def test_plan_guard_failure_propagates_before_output_validation(self):
        check = mock.Mock(side_effect=RuntimeError('synthetic plan guard rejection'))
        with mock.patch.dict(sys.modules, {'followup_guards_v34': SimpleNamespace(validate_tx_plan=check)}):
            with mock.patch.object(adapter, 'validate_bound') as validate_bound:
                with self.assertRaisesRegex(RuntimeError, 'synthetic plan guard rejection'):
                    adapter.validate('/not-opened', durable_transactions=True)
                check.assert_called_once_with()
                validate_bound.assert_not_called()

    def test_temporary_import_binding_restored_on_success_and_failure(self):
        sentinels = {name: object() for name in ('snapshot_profile', 'validate_relational')}
        with mock.patch.dict(sys.modules, sentinels):
            self.run_rows(diagnostic(self.profile))
            for name, sentinel in sentinels.items():
                self.assertIs(sys.modules[name], sentinel)
            rows = diagnostic(self.profile)
            rows[-1]['new_orders'] = 3
            with self.assertRaisesRegex(ValueError, 'warm-up/measurement totals'):
                self.run_rows(rows)
            for name, sentinel in sentinels.items():
                self.assertIs(sys.modules[name], sentinel)


if __name__ == '__main__':
    unittest.main()
