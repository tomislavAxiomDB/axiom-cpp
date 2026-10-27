"""Fake-only staging checks; no benchmark, GDB inferior, or device access."""
import copy
import csv
import io
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import run_arm
import stage_guard as guard
from frozen import B, R, S, digest, load, read


class StagingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.runner = run_arm.prepared_runner()
        cls.plan = guard.validate_plan('a5b')

    def test_exact_A_plan_and_no_other_arms(self):
        self.assertEqual(self.plan['records'], 5000000000)
        self.assertEqual(self.plan['operations'], 1000000000)
        for name in ('b5b', 'e5b', 'tx'):
            with self.assertRaises(AssertionError):
                guard.validate_plan(name)

    def test_reject_parameter_environment_and_scale_drift(self):
        target = S / 'a5b/plan.json'
        original = guard.read
        mutations = [
            lambda p: p['argv'].__setitem__(p['argv'].index('axiom.memtable_bytes=23920640'), 'axiom.memtable_bytes=11960320'),
            lambda p: p['argv'].__setitem__(p['argv'].index('axiom.memtable_pipeline_budget_bytes=1275068416'), 'axiom.memtable_pipeline_budget_bytes=637534208'),
            lambda p: p['environment'].__setitem__('MALLOC_ARENA_MAX', '32'),
            lambda p: p['environment'].__setitem__('AXIOM_IO_SCHED_MODE', 'off'),
            lambda p: p.__setitem__('operations', 10000),
            lambda p: p['headroom'].__setitem__('minimum_free_bytes', 0),
            lambda p: p.__setitem__('expected_configuration', p['expected_configuration'].replace('compaction_threads=4', 'compaction_threads=8')),
        ]
        for mutate in mutations:
            candidate = copy.deepcopy(self.plan)
            mutate(candidate)
            with patch.object(guard, 'read', side_effect=lambda path: candidate if Path(path) == target else original(path)):
                with self.assertRaises(AssertionError):
                    guard.validate_plan('a5b')

    def test_unselected_execution_refuses_before_predecessor_actions(self):
        with self.assertRaisesRegex(AssertionError, 'not selected'):
            guard.validate_arm_predecessor('a5b')

    def test_cancelled_predecessor_receipt_and_no_live_process_gates(self):
        import validate_plan as base_guard
        receipt = dict(state='PASS', permission_restore='PASS', native_gone=True, controller_gone=True,
                       archive=dict(state='VERIFIED', archive='/fake/p33.tar.gz', sha256='verified'),
                       deletion=dict(state='PASS', other_files_unchanged=True,
                                     namespace='axiom-ycsb-a5b-pipeline-budget-2x-v33.20261023'))
        target = R / 'pipeline-budget-2x-v33/cancellation-final.json'
        original = guard.read
        active = {'pid': '0', 'state': 'inactive'}
        with patch.object(guard, 'read', side_effect=lambda path: receipt if Path(path) == target else original(path)), \
             patch.object(guard, 'digest', return_value='verified'), \
             patch.object(base_guard.prior, 'require_gone'), \
             patch.object(guard.subprocess, 'check_output', side_effect=lambda args, **kw: active['pid' if args[-2] == 'MainPID' else 'state']):
            guard.validate_cancelled_predecessor()
            for key, bad in [('state', 'RUNNING'), ('permission_restore', 'FAILED'), ('native_gone', False), ('controller_gone', False)]:
                old = receipt[key]; receipt[key] = bad
                with self.assertRaises(AssertionError):
                    guard.validate_cancelled_predecessor()
                receipt[key] = old
            receipt['deletion']['other_files_unchanged'] = False
            with self.assertRaises(AssertionError):
                guard.validate_cancelled_predecessor()
            receipt['deletion']['other_files_unchanged'] = True
            active['pid'] = '123'
            with self.assertRaises(AssertionError):
                guard.validate_cancelled_predecessor()

    def test_frozen_loader_refuses_ambiguous_or_missing_substitutions(self):
        with self.assertRaisesRegex(AssertionError, 'unexpected inherited shape'):
            load('bad', R / 'verify_rolling_pressure_cache.py', [('not-present', 'replacement', 1)])

    def test_sample_validator_uses_actual_doubled_budget(self):
        samples = self.runner.lifecycle.sharing_v16_common.verify_rolling_pressure_cache
        budget, slab = 1275068416, samples.SLAB
        self.assertEqual(samples.PIPELINE, budget)
        self.assertEqual(samples.check_samples.__defaults__, (budget,))
        self.assertEqual(samples.check_foreground.__defaults__, (budget,))
        row = dict(cache_pipeline_reserved_now=str(slab), cache_pipeline_reserved_peak=str(slab),
                   memtable_reserved_now=str(budget - slab), memtable_reservation_limit=str(budget),
                   compaction_workspace_reserved_now='0', compaction_workspace_limit='0',
                   resident_pipeline_limit=str(budget), cache_pipeline_reclaims='0', cache_pipeline_reclaim_ns='0')
        end = dict(row, cache_pipeline_reserved_now='0', memtable_reserved_now='0')
        self.assertEqual(samples.check_samples([row, row, end])['sampled_joint_peak_bytes'], budget)
        for mutation in ({'memtable_reservation_limit': '637534208'},
                         {'memtable_reserved_now': str(budget - slab + 1)},
                         {'cache_pipeline_reserved_peak': str(budget + 1)},
                         {'compaction_workspace_reserved_now': '1'}):
            with self.assertRaises(ValueError):
                samples.check_samples([row, dict(row, **mutation), end])
        with self.assertRaises(ValueError):
            samples.check_samples([row, row, row])

    def test_inherited_cache_self_checks_at_new_budget(self):
        samples = self.runner.lifecycle.sharing_v16_common.verify_rolling_pressure_cache
        result = unittest.TestResult()
        unittest.defaultTestLoader.loadTestsFromTestCase(samples.Tests).run(result)
        self.assertTrue(result.wasSuccessful(), (result.errors, result.failures))
        self.assertEqual(result.testsRun, 2)

    def test_terminal_validator_accepts_only_new_budget_and_preserves_bounds(self):
        runtime = self.runner.lifecycle.sharing_v16_common
        budget, slab = 1275068416, runtime.verify_rolling_pressure_cache.SLAB
        memory = dict(pipeline_budget_bytes=budget, resident_pipeline_budget_bytes=budget,
                      reserved_bytes_peak=budget, cache_peak_reserved_bytes=slab,
                      reserved_bytes_now=0, cache_reserved_bytes=0, live_reservations_now=0,
                      compaction_workspace_reserved_bytes=0, compaction_workspace_live_reservations=0)
        cache = dict(elastic_bytes=0, elastic_peak_bytes=slab, floor_bytes=65536,
                     elastic_control_bytes=9336, slots=16, resident=0, elastic_grows=1,
                     elastic_shrinks=1, hits=1, misses=1, budget_mb=0)
        row = dict(cache_pipeline_reserved_now=str(slab), cache_pipeline_reserved_peak=str(slab),
                   memtable_reserved_now=str(budget - slab), memtable_reservation_limit=str(budget),
                   compaction_workspace_reserved_now='0', compaction_workspace_limit='0',
                   resident_pipeline_limit=str(budget), cache_pipeline_reclaims='0', cache_pipeline_reclaim_ns='0')
        end = dict(row, cache_pipeline_reserved_now='0', memtable_reserved_now='0')
        metrics = {'effective_configuration': self.plan['expected_configuration'],
                   'axiom-wal-sync': {'ops': '0'},
                   'axiom-scan': {'scan_errors': '0', 'db_errors': '0', 'decode_errors': '0'}}
        fields = lambda values: ' '.join(f'{key}={value}' for key, value in values.items())
        with tempfile.TemporaryDirectory() as temp:
            packet = Path(temp)
            (packet / 'plan.json').write_text(json.dumps(self.plan))
            with (packet / 'memory-samples.tsv').open('w') as stream:
                writer = csv.DictWriter(stream, fieldnames=list(row), delimiter='\t')
                writer.writeheader(); writer.writerows([row, row, end])
            def log(values):
                (packet / 'run.log').write_text(
                    f'[config] page_cache_share_pipeline=1 floor_bytes=65536 idle_tail_policy=drain elastic_slab_bytes={slab} elastic_control_bytes=9336\n'
                    '[axiom-memory] ' + fields(values) + '\n[axiom-cache] phase=foreground ' + fields(cache) + '\n'
                    '[axiom-io-foreground] class=wal-wr ops=0 bytes=0\n[axiom-io-foreground] class=wal-fsync ops=0 bytes=0\n')
            log(memory)
            checked = runtime.validate_runtime('a', packet, metrics)
            self.assertEqual(checked['sampled_memory']['pipeline_limit_bytes'], budget)
            for mutation in ({'pipeline_budget_bytes': 637534208}, {'resident_pipeline_budget_bytes': 637534208},
                             {'reserved_bytes_peak': budget + 1}, {'cache_peak_reserved_bytes': budget + 1},
                             {'reserved_bytes_now': 1}):
                log(dict(memory, **mutation))
                with self.assertRaises(AssertionError):
                    runtime.validate_runtime('a', packet, metrics)

    def preflight(self, mutate=None, pc=1234):
        commands = []
        config = dict(page_cache_share_pipeline=True, page_cache_bytes=65536,
                      memtable_pipeline_budget_bytes=1275068416, max_memtable_size=23920640,
                      resident_pipeline_budget_bytes=0)
        if mutate:
            config.update(mutate)
        fake = SimpleNamespace(
            Breakpoint=lambda spec: (commands.append(('breakpoint', spec)) or
                SimpleNamespace(is_valid=lambda: True, locations=[SimpleNamespace(address=1234)])),
            execute=lambda command: commands.append(command),
            parse_and_eval=lambda expr: pc if expr == '$pc' else SimpleNamespace(dereference=lambda: config),
            selected_frame=lambda: SimpleNamespace(architecture=lambda: SimpleNamespace(name=lambda: 'i386:x86-64')))
        code = (S / 'preflight-budget-2x.gdb').read_text().split('\npython\n', 1)[1].rsplit('\nend', 1)[0]
        with patch.dict(sys.modules, {'gdb': fake}), patch('sys.stdout', new=io.StringIO()) as output:
            exec(compile(code, 'fake-preflight', 'exec'), {})
        return commands, output.getvalue()

    def test_constructor_entry_preflight_uses_no_continue(self):
        commands, output = self.preflight()
        self.assertTrue(commands[0][1].startswith("*'axiom::Database::Database"))
        self.assertEqual(commands[1:], ['run', 'kill', 'quit 0'])
        self.assertIn('CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION', output)
        self.assertIn('pipeline_bytes=1275068416', output)

    def test_constructor_rejects_old_budget_per_shard_and_cache_drift(self):
        for mutation in ({'memtable_pipeline_budget_bytes': 637534208}, {'max_memtable_size': 11960320},
                         {'page_cache_bytes': 0}, {'page_cache_share_pipeline': False},
                         {'resident_pipeline_budget_bytes': 1275068416}):
            commands, output = self.preflight(mutation)
            self.assertEqual(commands[-1], 'quit 1')
            self.assertNotIn('CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION', output)
        commands, output = self.preflight(pc=1235)
        self.assertEqual(commands[-1], 'quit 1')

    def test_exact_printed_config_guard_prevents_native_start(self):
        lifecycle = self.runner.lifecycle
        catalog = {'nodes': {}, 'allocated_bytes': 0,
                   'info': {'capacity_bytes': lifecycle.observe.CAPACITY, 'data_start_bytes': 0}}
        with tempfile.TemporaryDirectory() as temp:
            packet = Path(temp)
            def fake_gdb(argv, **kwargs):
                self.assertEqual(argv[4], str(S / 'preflight-budget-2x.gdb'))
                kwargs['stdout'].write(self.plan['expected_configuration'].replace('flush_threads=8', 'flush_threads=16') + '\n'
                                       'CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION\n')
                return SimpleNamespace(returncode=0)
            with patch.object(lifecycle, 'idle_catalog', return_value=catalog), \
                 patch.object(lifecycle.subprocess, 'run', side_effect=fake_gdb), \
                 patch.object(lifecycle, 'run_native') as native:
                with self.assertRaises(AssertionError):
                    lifecycle.measured_and_reopen(self.plan, self.plan['environment'], packet)
                native.assert_not_called()

    def test_inherited_packet_and_tooling_hashes_unchanged(self):
        for path, expected in read(S / 'derivation-inputs.json')['sha256'].items():
            self.assertEqual(digest(path), expected, path)


if __name__ == '__main__':
    unittest.main(verbosity=2)
