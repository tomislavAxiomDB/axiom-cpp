"""Small fake-only tests for the new followup bindings; no native/device I/O."""
import copy
from pathlib import Path
import unittest
from unittest.mock import patch

import finish_tx
import followup_guards_v34 as guard
from frozen import P34, Q, S, digest, read
import run_e
import run_tx


class FollowupTests(unittest.TestCase):
    def with_document(self, path, value):
        original = guard.read
        return patch.object(guard, 'read', side_effect=lambda p: value if Path(p) == path else original(p))

    def test_E_exact_two_capacity_plan(self):
        plan = guard.validate_plan()
        self.assertEqual((plan['records'], plan['operations'], plan['wal']), (5000000000, 200000000, 'off'))
        self.assertIn('axiom.memtable_bytes=23920640', plan['argv'])
        self.assertIn('axiom.memtable_pipeline_budget_bytes=1275068416', plan['argv'])
        for mutation in (
            lambda p: p['argv'].__setitem__(p['argv'].index('axiom.memtable_bytes=23920640'), 'axiom.memtable_bytes=11960320'),
            lambda p: p['argv'].__setitem__(p['argv'].index('axiom.memtable_pipeline_budget_bytes=1275068416'), 'axiom.memtable_pipeline_budget_bytes=637534208'),
            lambda p: p['environment'].__setitem__('MALLOC_ARENA_MAX', '32'),
            lambda p: p.__setitem__('operations', 10000),
            lambda p: p.__setitem__('expected_configuration', p['expected_configuration'].replace('flush_threads=8', 'flush_threads=16'))):
            changed = copy.deepcopy(plan); mutation(changed)
            with self.with_document(S / 'e5b/plan.json', changed), self.assertRaises(AssertionError):
                guard.validate_plan()

    def test_TX_exact_profile_and_protocol(self):
        plan = guard.validate_tx_plan()
        profile = read(S / 'tx/snapshot_production_profile.json')
        for field, value in (('memtable_bytes', 637534208), ('write_buffer_bytes', 11960320),
                             ('compaction_threads', 8), ('malloc_arena_max', 32)):
            changed = copy.deepcopy(profile); changed['engines']['axiom'][field] = value
            with self.with_document(S / 'tx/snapshot_production_profile.json', changed), self.assertRaises(AssertionError):
                guard.validate_tx_plan()
        for option, value in (('--durability', 'async'), ('--target-records', '100000'), ('--readers', '48')):
            changed = copy.deepcopy(plan); changed['argv'][changed['argv'].index(option) + 1] = value
            with self.with_document(S / 'tx/plan.json', changed), self.assertRaises(AssertionError):
                guard.validate_tx_plan()

    def test_unselected_followups_do_not_reach_predecessor_checks(self):
        with patch.object(guard, 'validate_A') as check:
            with self.assertRaisesRegex(AssertionError, 'not selected'):
                guard.validate_arm_predecessor('e5b')
            with self.assertRaisesRegex(AssertionError, 'not selected'):
                guard.validate_tx_predecessors()
            check.assert_not_called()

    def test_selection_requires_A_and_TX_requires_E(self):
        with self.with_document(S / 'execution-selection.json', {'e5b': 'READY', 'tx': 'READY'}), \
             patch.object(guard, 'validate_A') as check_A, patch.object(guard, 'completed_ycsb') as check_E:
            guard.validate_arm_predecessor('e5b')
            check_A.assert_called_once_with(); check_E.assert_not_called()
            guard.validate_tx_predecessors()
            self.assertEqual(check_A.call_count, 2)
            check_E.assert_called_once_with(S / 'e5b', 'e5b')
        with self.with_document(S / 'execution-selection.json', {'e5b': 'READY', 'tx': 'READY'}), \
             patch.object(guard, 'validate_A', side_effect=AssertionError('A not accepted')):
            with self.assertRaisesRegex(AssertionError, 'A not accepted'):
                guard.validate_arm_predecessor('e5b')
            with self.assertRaisesRegex(AssertionError, 'A not accepted'):
                guard.validate_tx_predecessors()

    def test_predecessor_acceptance_required_first(self):
        with self.with_document(P34 / 'a5b/acceptance.json', {'state': 'NOT_ACCEPTED'}), \
             patch.object(guard.subprocess, 'check_output') as systemctl:
            with self.assertRaisesRegex(AssertionError, 'not accepted'):
                guard.completed_ycsb(P34 / 'a5b', 'a5b')
            systemctl.assert_not_called()

    def test_E_inherits_actual_budget_bounds_and_constructor_preflight(self):
        runner = run_e.prepared_runner()
        self.assertEqual(runner.S, S)
        samples = runner.lifecycle.sharing_v16_common.verify_rolling_pressure_cache
        self.assertEqual(samples.PIPELINE, 1275068416)
        self.assertEqual(samples.check_samples.__defaults__, (1275068416,))
        self.assertEqual(digest(S / 'preflight-budget-2x.gdb'), digest(P34 / 'preflight-budget-2x.gdb'))
        self.assertIn(str(S / 'preflight-budget-2x.gdb'), runner.lifecycle.measured_and_reopen.__code__.co_consts)

    def test_TX_runner_binds_local_validator_without_running(self):
        runner = run_tx.prepared_runner()
        self.assertEqual(runner.PACKET, S / 'tx')
        self.assertEqual(runner.UNIT, 'axiom-ycsb-eval-relational-durable-both-2x-v34.service')
        self.assertIn(str(S / 'validate_tx_output.py'), runner.main.__code__.co_consts)
        self.assertIn('followup_guards_v34', runner.main.__code__.co_names)

    def test_finish_substitutions_are_exact_without_executing_cleanup(self):
        source = (Q / 'finish_tx.py').read_text()
        for old, new, count in finish_tx.substitutions():
            self.assertEqual(source.count(old), count)
            source = source.replace(old, new)
        compile(source, 'isolated-finish-tx', 'exec')
        self.assertIn('runner = cleanup_lifecycle()', source)
        self.assertIn("namespace=='axiom-durable-tx-both-2x-v34.20261023'", source)
        self.assertIn("cleanup['state']=='PASS'", source)


if __name__ == '__main__':
    unittest.main(verbosity=2)
