"""Small negative checks for the new plan/binding/predecessor boundary; no database runs."""
import copy
import json
from pathlib import Path
import sys
import types
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
import stage_guard as guard
from frozen import B, R, S, read


class StagingTests(unittest.TestCase):
    def test_exact_original_plan_and_single_arm(self):
        plan = guard.validate_plan('a5b')
        self.assertEqual(plan['expected_configuration'], read(B / 'a5b/plan.json')['expected_configuration'])
        self.assertIn('axiom.memtable_bytes=11960320', plan['argv'])
        self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', plan['argv'])
        for name in ('e5b', 'tx', 'b5b'):
            with self.assertRaises(AssertionError):
                guard.validate_plan(name)

    def test_config_drift_is_rejected(self):
        original = read(S / 'a5b/plan.json')
        cases = []
        for old, new in [('axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.memtable_pipeline_budget_bytes=1275068416'),
                         ('axiom.memtable_bytes=11960320', 'axiom.memtable_bytes=23920640'),
                         ('operationcount=1000000000', 'operationcount=10000'),
                         ('axiom.disable_wal=true', 'axiom.disable_wal=false')]:
            plan = copy.deepcopy(original)
            plan['argv'][plan['argv'].index(old)] = new
            cases.append(plan)
        for key, value in [('MALLOC_ARENA_MAX', '2'), ('AXIOM_IO_SCHED_MODE', 'off')]:
            plan = copy.deepcopy(original)
            plan['environment'][key] = value
            cases.append(plan)
        plan = copy.deepcopy(original)
        plan['expected_configuration'] = plan['expected_configuration'].replace('flush_threads=8 ', 'flush_threads=4 ')
        cases.append(plan)
        plan = copy.deepcopy(original)
        plan['headroom']['minimum_free_bytes'] = 0
        cases.append(plan)
        for plan in cases:
            with self.subTest(plan=plan), patch.object(guard, 'read', side_effect=lambda path: plan if Path(path) == S / 'a5b/plan.json' else read(path)):
                with self.assertRaises(AssertionError):
                    guard.validate_plan('a5b')

    def test_unselected_run_refuses_before_predecessor_io(self):
        with patch.object(guard, 'read', return_value={'state': 'NOT_SELECTED'}), patch.object(guard, 'validate_predecessor') as predecessor:
            with self.assertRaisesRegex(AssertionError, 'not selected'):
                guard.validate_arm_predecessor('a5b')
            predecessor.assert_not_called()

    def candidate_reports(self):
        changed = sorted(guard.CHANGED)
        old_files = {name: 'old-' + name for name in changed + ['src/database.cpp']}
        new_files = dict(old_files)
        new_files.update({name: 'new-' + name for name in changed})
        manifest = {'source': str(guard.W), 'snapshot': str(R / 'source-v35'),
                    'parent_manifest': str(R / 'source-v32-manifest.json'),
                    'files': new_files, 'candidate_changes': changed}
        qualification = {'state': 'PASS', 'source_manifest': str(guard.SOURCE_MANIFEST),
                         'source_manifest_sha256': 'source-sha', 'steps': [{'returncode': 0}]}
        build = dict(qualification)
        build.update(qualification=str(S / 'qualification-status.json'), qualification_sha256='qualification-sha',
                     binaries={str(guard.BINARY): 'binary-sha'})
        reports = {guard.SOURCE_MANIFEST: manifest, R / 'source-v32-manifest.json': {'files': old_files},
                   S / 'qualification-status.json': qualification, S / 'benchmark-build.json': build}
        hashes = {guard.SOURCE_MANIFEST: 'source-sha', S / 'qualification-status.json': 'qualification-sha',
                  S / 'benchmark-build.json': 'build-sha', guard.BINARY: 'binary-sha'}
        for name, sha in new_files.items():
            hashes[guard.W / name] = hashes[R / 'source-v35' / name] = sha
        return reports, hashes

    def check_reports(self, reports, hashes):
        with patch.object(guard, 'read', side_effect=lambda path: reports[Path(path)]), \
             patch.object(guard, 'digest', side_effect=lambda path: hashes[Path(path)]):
            return guard.verify_candidate_reports()

    def test_matching_candidate_is_bound(self):
        reports, hashes = self.candidate_reports()
        identities = self.check_reports(reports, hashes)
        self.assertEqual(identities[str(guard.BINARY)], 'binary-sha')
        self.assertEqual(len(identities), 4)

    def test_candidate_identity_mismatches_rejected(self):
        cases = [
            (S / 'qualification-status.json', 'state', 'FAILED'),
            (S / 'benchmark-build.json', 'state', 'BUILDING'),
            (S / 'qualification-status.json', 'source_manifest_sha256', 'old-source-sha'),
            (S / 'benchmark-build.json', 'source_manifest_sha256', 'old-source-sha'),
            (S / 'benchmark-build.json', 'qualification_sha256', 'old-qualification-sha'),
            (S / 'qualification-status.json', 'steps', [{'returncode': 1}]),
        ]
        for path, key, value in cases:
            reports, hashes = self.candidate_reports()
            reports[path][key] = value
            with self.subTest(path=path, key=key), self.assertRaises(AssertionError):
                self.check_reports(reports, hashes)
        for path in (guard.BINARY, guard.W / 'src/trl_map.cpp', R / 'source-v35/src/trl_map.cpp'):
            reports, hashes = self.candidate_reports()
            hashes[path] = 'changed-after-build'
            with self.subTest(path=path), self.assertRaises(AssertionError):
                self.check_reports(reports, hashes)

    def test_unapproved_source_delta_rejected(self):
        reports, hashes = self.candidate_reports()
        reports[guard.SOURCE_MANIFEST]['files']['src/database.cpp'] = 'unexpected'
        with self.assertRaisesRegex(AssertionError, 'unapproved engine delta'):
            self.check_reports(reports, hashes)

    def test_checkpoint_changes_do_not_count_as_engine_changes(self):
        reports, hashes = self.candidate_reports()
        reports[guard.SOURCE_MANIFEST]['files']['bench/checkpoints/ACTIVE.md'] = 'checkpoint-new'
        reports[R / 'source-v32-manifest.json']['files']['bench/checkpoints/ACTIVE.md'] = 'checkpoint-old'
        hashes[R / 'source-v35/bench/checkpoints/ACTIVE.md'] = 'checkpoint-new'
        self.check_reports(reports, hashes)

    def test_new_binding_required_and_changed_binding_rejected(self):
        with patch.object(guard, 'verify_staging'), patch.object(guard, 'read', side_effect=FileNotFoundError):
            with self.assertRaises(FileNotFoundError):
                guard.verify_references()
        with patch.object(guard, 'verify_staging'), patch.object(guard, 'read', return_value={
                'state': 'QUALIFIED_AND_BOUND', 'staging_manifest_sha256': 'manifest', 'sha256': {'binary': 'old'}}), \
             patch.object(guard, 'digest', return_value='manifest'), \
             patch.object(guard, 'verify_candidate_reports', return_value={'binary': 'new'}):
            with self.assertRaisesRegex(AssertionError, 'changed after sealing'):
                guard.verify_references()

    def test_predecessor_failure_rejected(self):
        packet = guard.PREVIOUS
        names = ['plan.json', 'run-status.json', 'native-identity.json', 'native-result.json',
                 'reopen-native-identity.json', 'reopen-native-result.json', 'summary.json', 'archive.json', 'deletion.json']
        saved = {packet / name: read(packet / name) for name in names}
        unit = saved[packet / 'run-status.json']['unit']
        def run(documents, mainpid='0'):
            with patch.object(guard, 'read', side_effect=lambda path: documents[Path(path)]), \
                 patch.object(guard, 'digest', return_value=saved[packet / 'archive.json']['sha256']), \
                 patch.object(guard, 'require_gone'), \
                 patch.object(guard.subprocess, 'check_output', side_effect=lambda argv, **kwargs: mainpid if 'MainPID' in argv else 'inactive'):
                guard.verify_completed_lifecycle(packet, unit)
        run(saved)  # Old candidate's performance rejection does not imply failed lifecycle.
        cases = [('run-status.json', 'permission_restore', 'FAILED'),
                 ('native-result.json', 'returncode', 1),
                 ('summary.json', 'reopen', 'FAILED'),
                 ('summary.json', 'retained_files_unchanged', False),
                 ('deletion.json', 'other_files_unchanged', False),
                 ('archive.json', 'state', 'UNVERIFIED')]
        for name, key, value in cases:
            documents = copy.deepcopy(saved)
            documents[packet / name][key] = value
            with self.subTest(name=name, key=key), self.assertRaises(AssertionError):
                run(documents)
        with self.assertRaises(AssertionError):
            run(saved, '123')

    def test_initial_catalog_exactly_preserved(self):
        retained = read(guard.PREVIOUS / 'catalog-before.json')
        guard.validate_initial_catalog(retained)
        for catalog in [dict(retained, allocated_bytes=retained['allocated_bytes'] + 4096),
                        dict(retained, nodes=dict(retained['nodes']) | {'unexpected': {}})]:
            with self.assertRaises(AssertionError):
                guard.validate_initial_catalog(catalog)

    def test_live_catalog_representation_and_metadata_mutations(self):
        retained = read(guard.PREVIOUS / 'catalog-before.json')
        name = next(name for name, node in retained['nodes'].items() if len(node['allocations']) >= 2)
        raw = dict(retained, nodes=dict(retained['nodes']))
        raw['nodes'][name] = dict(raw['nodes'][name], allocations=[tuple(pair) for pair in raw['nodes'][name]['allocations']])
        self.assertNotEqual(raw['nodes'], retained['nodes'])
        guard.validate_initial_catalog(raw)
        for field in ('mask', 'physical_unit', 'allocation_order', 'id', 'size', 'directory', 'name'):
            changed = dict(raw, nodes=dict(raw['nodes']))
            node = copy.deepcopy(changed['nodes'][name])
            changed['nodes'][name] = node
            if field in ('mask', 'physical_unit'):
                pair = list(node['allocations'][0])
                pair[1 if field == 'mask' else 0] ^= 1
                node['allocations'][0] = tuple(pair)
            elif field == 'allocation_order':
                node['allocations'][0], node['allocations'][1] = node['allocations'][1], node['allocations'][0]
            elif field in ('id', 'size'):
                node[field] += 1
            elif field == 'directory':
                node[field] = not node[field]
            else:
                changed['nodes'][name + '-renamed'] = changed['nodes'].pop(name)
            with self.subTest(field=field), self.assertRaisesRegex(AssertionError, 'retained catalog changed'):
                guard.validate_initial_catalog(changed)

    def test_constructor_preflight_limits_and_first_instruction(self):
        script = (S / 'preflight-original-1x.gdb').read_text().split('python\n', 1)[1].rsplit('\nend', 1)[0]
        config = {'page_cache_share_pipeline': True, 'page_cache_bytes': 65536,
                  'memtable_pipeline_budget_bytes': 637534208, 'max_memtable_size': 11960320,
                  'resident_pipeline_budget_bytes': 0}
        def exercise(values, pc=123):
            events = []
            location = types.SimpleNamespace(address=123)
            def breakpoint(expression):
                self.assertTrue(expression.startswith('*'))
                return types.SimpleNamespace(is_valid=lambda: True, locations=[location])
            fake = types.SimpleNamespace(Breakpoint=breakpoint, execute=events.append,
                parse_and_eval=lambda expression: pc if expression == '$pc' else types.SimpleNamespace(dereference=lambda: values),
                selected_frame=lambda: types.SimpleNamespace(architecture=lambda: types.SimpleNamespace(name=lambda: 'i386:x86-64')))
            with patch.dict(sys.modules, gdb=fake), patch('builtins.print'):
                exec(compile(script, 'constructor-preflight', 'exec'), {})
            self.assertNotIn('continue', events)
            return events
        self.assertEqual(exercise(config), ['run', 'kill', 'quit 0'])
        for key, value in [('max_memtable_size', 23920640), ('memtable_pipeline_budget_bytes', 1275068416),
                           ('page_cache_share_pipeline', False), ('page_cache_bytes', 0), ('resident_pipeline_budget_bytes', 1)]:
            self.assertEqual(exercise(dict(config, **{key: value}))[-1], 'quit 1')
        self.assertEqual(exercise(config, pc=124)[-1], 'quit 1')

    def test_adapter_uses_new_build_and_original_budget_checks(self):
        import run_arm
        runner = run_arm.prepared_runner()
        self.assertEqual(runner.P.parent, S)
        self.assertIs(runner.validate_plan, guard.validate_plan)
        self.assertIs(runner.lifecycle.validate_initial_catalog, guard.validate_initial_catalog)
        self.assertEqual(runner.lifecycle.sharing_v16_common.verify_rolling_pressure_cache.PIPELINE, 637534208)


if __name__ == '__main__':
    unittest.main(verbosity=2)
