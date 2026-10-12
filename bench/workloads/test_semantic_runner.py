"""Failure-path checks; no real database, raw device or service is touched."""
import contextlib
import io
import json
import os
import signal
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import run_semantic_comparison as runner


class RunnerTests(unittest.TestCase):
    def test_retained_axiom_records_completed_equivalent_native_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            spec = {'workload': 'relational', 'commands': {
                engine: ['binary', '--db', '/new', '--queries', '10000']
                for engine in ('axiom', 'rocksdb')}}
            runner.save(root / 'comparison.json', {'state': 'PASS'})
            (root / 'axiom.jsonl').write_text('completed native evidence')
            prior = {'axiom': {'storage_namespace': 'old', 'point_read_execution': 'v2'},
                     'rocksdb': {'point_read_execution': 'v2'}}
            current = {'axiom': {'storage_namespace': 'new', 'point_read_execution': 'v2'},
                       'rocksdb': {'point_read_execution': 'v2'}}
            with patch.object(runner, 'verify_packet', return_value=(spec, prior)), \
                 patch('validate_relational.validate', return_value={'status': 'PASS'}), \
                 patch.object(runner.subprocess, 'Popen') as launch:
                reference = runner.retained_axiom(root, spec, current)
                self.assertFalse(reference['rerun'])
                self.assertEqual(reference['output_sha256'], runner.digest(root / 'axiom.jsonl'))
                drift = json.loads(json.dumps(current)); drift['rocksdb']['point_read_execution'] = 'v1'
                with self.assertRaisesRegex(RuntimeError, 'effective configuration differs'):
                    runner.retained_axiom(root, spec, drift)
                runner.save(root / 'comparison.json', {'state': 'RUNNING'})
                with self.assertRaisesRegex(RuntimeError, 'did not pass'):
                    runner.retained_axiom(root, spec, current)
                launch.assert_not_called()

    def test_reuse_axiom_launches_only_rocks_with_calibration_and_no_raw_access(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
            root = Path(directory) / 'new'; root.mkdir()
            prior = Path(directory) / 'prior.jsonl'; prior.write_text('retained candidate output\n')
            reference = {'output': str(prior), 'output_sha256': runner.digest(prior),
                         'validation': {'status': 'PASS'}, 'rerun': False}
            spec = {'workload': 'relational-mixed', 'retained_pool': {'device': '/dev/mocked-only'},
                    'filesystem_calibration': {}, 'commands': {
                        'axiom': ['must-never-launch-axiom'], 'rocksdb': ['fresh-rocks-native']}}
            stack.enter_context(patch.object(sys, 'argv', ['runner', '--packet', str(root),
                '--unit', 'mocked-only.service', '--reuse-axiom', str(Path(directory))]))
            stack.enter_context(patch.object(runner, 'verify_packet', return_value=(spec, {})))
            candidate = stack.enter_context(patch.object(runner, 'retained_axiom', return_value=reference))
            control = stack.enter_context(patch.object(runner, 'retained_rocksdb'))
            stack.enter_context(patch.object(runner.fcntl, 'flock'))
            stack.enter_context(patch.object(runner.signal, 'signal'))
            stack.enter_context(patch.object(runner, 'check_service'))
            stack.enter_context(patch.object(runner, 'identity_idle'))
            stack.enter_context(patch.object(runner, 'capacity', return_value={'ready': True}))
            raw = stack.enter_context(patch.object(runner, 'raw_capacity', side_effect=AssertionError('raw access')))
            stack.enter_context(patch.object(runner, 'output', return_value=str(os.getpid())))
            privileged = stack.enter_context(patch.object(runner.subprocess, 'run'))
            filesystem = stack.enter_context(patch.object(runner, 'prepare_filesystem_parent'))
            commands = []
            class Child:
                pid = os.getpid()
                def wait(self): return 0
                def poll(self): return 0
            def launch(command, **kwargs):
                commands.append(command)
                kwargs['stdout'].write('native rocks output\n' if command[0] == 'fresh-rocks-native'
                                       else 'FIOCAL qualified fixture\n')
                kwargs['stdout'].flush()
                return Child()
            stack.enter_context(patch.object(runner.subprocess, 'Popen', side_effect=launch))
            runner.main(result_validator=lambda path: {'status': 'PASS'})
            status = json.loads((root / 'comparison.json').read_text())
            self.assertEqual(status['state'], 'PASS')
            self.assertEqual(status['execution_mode'], 'retained-axiom')
            self.assertEqual(status['executed_engines'], ['rocksdb'])
            self.assertEqual([step['name'] for step in status['steps']],
                             ['calibration-before', 'rocksdb', 'calibration-after'])
            self.assertEqual([command[0] for command in commands], ['bash', 'fresh-rocks-native', 'bash'])
            self.assertEqual(status['retained_axiom'], reference)
            self.assertEqual((root / 'axiom.jsonl').read_bytes(), prior.read_bytes())
            self.assertEqual(runner.digest(root / 'axiom.jsonl'), reference['output_sha256'])
            self.assertNotIn('permission_restore', status)
            candidate.assert_called_once(); filesystem.assert_called_once_with(root)
            control.assert_not_called(); privileged.assert_not_called(); raw.assert_not_called()

    def test_reuse_axiom_does_not_override_a_callers_no_new_control_guard(self):
        with patch.object(sys, 'argv', ['runner', '--packet', '/unused', '--reuse-axiom', '/unused-prior']), \
             patch.object(runner, 'verify_packet') as verify:
            with self.assertRaisesRegex(RuntimeError, 'no new control is authorized'):
                runner.main(require_retained_control=True)
            verify.assert_not_called()

    def test_reuse_axiom_is_exclusive_with_other_execution_modes(self):
        for other in (['--axiom-only'], ['--reuse-rocksdb', '/unused-control']):
            with patch.object(sys, 'argv', ['runner', '--packet', '/unused',
                    '--reuse-axiom', '/unused-prior'] + other), \
                 patch.object(runner, 'verify_packet') as verify, \
                 contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit): runner.main()
                verify.assert_not_called()

    def test_axiom_only_completes_without_control_or_filesystem_work(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
            root = Path(directory)
            spec = {'workload': 'graph', 'retained_pool': {'device': '/dev/mocked-only'},
                    'commands': {'axiom': [sys.executable, '-c', 'raise SystemExit(0)'],
                                 'rocksdb': ['must-never-launch']}}
            stack.enter_context(patch.object(sys, 'argv', ['runner', '--packet', str(root),
                '--unit', 'mocked-only.service', '--axiom-only']))
            stack.enter_context(patch.object(runner, 'verify_packet', return_value=(spec, {})))
            stack.enter_context(patch.object(runner.fcntl, 'flock'))
            stack.enter_context(patch.object(runner.signal, 'signal'))
            stack.enter_context(patch.object(runner, 'check_service'))
            stack.enter_context(patch.object(runner, 'identity_idle'))
            stack.enter_context(patch.object(runner, 'capacity', return_value={'ready': True}))
            stack.enter_context(patch.object(runner, 'output', side_effect=lambda *args:
                str(os.getpid()) if args[0] == 'systemctl' else 'root:disk 660'))
            privileged = stack.enter_context(patch.object(runner.subprocess, 'run',
                return_value=subprocess.CompletedProcess([], 0)))
            filesystem = stack.enter_context(patch.object(runner, 'prepare_filesystem_parent'))
            control = stack.enter_context(patch.object(runner, 'retained_rocksdb'))
            runner.main(result_validator=lambda path: {'status': 'PASS'},
                        require_retained_control=True)
            status = json.loads((root / 'comparison.json').read_text())
            self.assertEqual(status['state'], 'PASS')
            self.assertEqual(status['execution_mode'], 'axiom-only')
            self.assertEqual(status['executed_engines'], ['axiom'])
            self.assertEqual([step['name'] for step in status['steps']], ['axiom'])
            self.assertEqual(status['permission_restore'], 'PASS')
            self.assertNotIn('retained_rocksdb', status)
            self.assertFalse((root / 'rocksdb.log').exists())
            control.assert_not_called()
            filesystem.assert_not_called()
            self.assertEqual(len(privileged.call_args_list), 4)
            self.assertTrue(all(call.args[0][2] in ('chown', 'chmod')
                                for call in privileged.call_args_list))

    def test_axiom_only_cannot_also_claim_an_equivalent_control(self):
        with patch.object(sys, 'argv', ['runner', '--packet', '/unused',
                '--axiom-only', '--reuse-rocksdb', '/unused-control']), \
             patch.object(runner, 'verify_packet') as verify, \
             contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                runner.main()
            verify.assert_not_called()

    def test_retained_sequential_control_rejects_batched_query_plan(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            spec = {'workload': 'relational-mixed', 'commands': {
                engine: ['binary', '--db', '/new', '--queries', '10000']
                for engine in ('axiom', 'rocksdb')}}
            prior = {'axiom': {'allocator': 'glibc'}, 'rocksdb': {}}
            candidate = {engine: {**config, 'point_read_execution': 'independent-point-batches-v1'}
                         for engine, config in prior.items()}
            with patch.object(runner, 'verify_packet', return_value=(spec, prior)), \
                 patch.object(runner.subprocess, 'Popen') as launch:
                with self.assertRaisesRegex(RuntimeError, 'effective configuration differs'):
                    runner.retained_rocksdb(root, spec, candidate)
                launch.assert_not_called()

    def test_retained_control_requires_completed_equivalent_configuration(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            spec = {'workload': 'relational', 'commands': {
                engine: ['binary', '--db', '/new', '--queries', '10000']
                for engine in ('axiom', 'rocksdb')}}
            config = {'axiom': {'allocator': 'glibc'}, 'rocksdb': {}}
            runner.save(root / 'comparison.json', {'state': 'FAILED'})
            runner.save(root / 'comparison-resumed.json', {'state': 'FAILED',
                'prior_comparison_sha256': runner.digest(root / 'comparison.json')})
            with patch.object(runner, 'verify_packet', return_value=(spec, config)):
                with self.assertRaisesRegex(RuntimeError, 'did not pass'):
                    runner.retained_rocksdb(root, spec, config)
                with self.assertRaisesRegex(RuntimeError, 'configuration differs'):
                    runner.retained_rocksdb(root, spec, {'axiom': {'allocator': 'changed'}})

    def test_retained_control_records_evidence_without_running_a_process(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            spec = {'workload': 'relational', 'commands': {
                engine: ['binary', '--db', '/new', '--queries', '10000']
                for engine in ('axiom', 'rocksdb')}}
            runner.save(root / 'comparison.json', {'state': 'PASS'})
            (root / 'rocksdb.jsonl').write_text('native evidence')
            prior = {'axiom': {'storage_namespace': 'old', 'allocator': 'glibc'}, 'rocksdb': {}}
            candidate = {'axiom': {'storage_namespace': 'new', 'allocator': 'glibc'}, 'rocksdb': {}}
            with patch.object(runner, 'verify_packet', return_value=(spec, prior)), \
                 patch('validate_relational.validate', return_value={'status': 'PASS'}), \
                 patch.object(runner.subprocess, 'Popen') as launch:
                result = runner.retained_rocksdb(root, spec, candidate)
                self.assertFalse(result['rerun'])
                self.assertEqual(result['output_sha256'], runner.digest(root / 'rocksdb.jsonl'))
                launch.assert_not_called()

    def test_parent_created_without_creating_or_replacing_database(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner.prepare_filesystem_parent(root)
            self.assertTrue((root / 'rocksdb').is_dir())
            self.assertFalse((root / 'rocksdb/db').exists())
            (root / 'rocksdb/db').mkdir()
            with self.assertRaisesRegex(RuntimeError, 'already exists'):
                runner.prepare_filesystem_parent(root)

    def test_parent_symlink_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); (root / 'rocksdb').symlink_to(root)
            with self.assertRaisesRegex(RuntimeError, 'symlink'):
                runner.prepare_filesystem_parent(root)

    def test_timestamp_is_accepted_by_existing_stop_guard(self):
        self.assertRegex(runner.utc(), r'^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$')

    def test_workload_cannot_target_retained_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / runner.PROFILE_PATH.name).write_bytes(runner.PROFILE_PATH.read_bytes())
            runner.save(root / 'manifest.json', {'qualification': {'state': 'PASS'}, 'files': {}, 'dynamic_libraries': {}})
            runner.save(root / 'experiment.json', {'workload': 'graph',
                'retained_pool': {'capacity_bytes': runner.PROFILE['raw_capacity_bytes'], 'logical_root': '/retained/db'},
                'commands': {'axiom': [str(root / 'axiom-graph'), '--db', '/retained/db',
                                       '--profile-lock', str(root / runner.PROFILE_PATH.name)]}})
            with patch.object(runner, 'preflight') as preflight:
                with self.assertRaisesRegex(RuntimeError, 'own child namespace'):
                    runner.verify_packet(root)
                preflight.assert_not_called()

    def test_corrupt_packet_rejected_before_preflight(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'binary').write_bytes(b'qualified')
            runner.save(root / 'manifest.json', {'qualification': {'state': 'PASS'},
                        'files': {'binary': runner.digest(root / 'binary')}, 'dynamic_libraries': {}})
            (root / 'binary').write_bytes(b'changed')
            with patch.object(runner, 'preflight') as preflight:
                with self.assertRaisesRegex(RuntimeError, 'frozen packet changed'):
                    runner.verify_packet(root)
                preflight.assert_not_called()

    def mixed_packet(self, root):
        (root / runner.PROFILE_PATH.name).write_bytes(runner.PROFILE_PATH.read_bytes())
        protocol = {'profile': 'relational-mixed-v1', 'warmup_seconds': 600,
                    'measurement_seconds': 1800}
        runner.save(root / 'relational_mixed_profile.json', protocol)
        runner.save(root / 'manifest.json', {'qualification': {'state': 'PASS'},
                    'files': {}, 'dynamic_libraries': {}})
        spec = {'workload': 'relational-mixed', 'retained_pool': {
            'capacity_bytes': runner.PROFILE['raw_capacity_bytes'], 'logical_root': '/retained/db'}, 'commands': {}}
        for engine in ('axiom', 'rocksdb'):
            database = ('/retained/db/' + root.name + '-relational-mixed'
                        if engine == 'axiom' else str(root / 'rocksdb/db'))
            spec['commands'][engine] = [str(root / (engine + '-relational-mixed')),
                '--db', database, '--profile-lock', str(root / runner.PROFILE_PATH.name),
                '--mixed-profile', str(root / 'relational_mixed_profile.json')]
            runner.save(root / (engine + '-expected-config.json'), {'mixed_profile': protocol})
        runner.save(root / 'experiment.json', spec)
        return spec, protocol

    def test_mixed_profile_external_path_rejected_before_preflight(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); spec, _ = self.mixed_packet(root)
            spec['commands']['axiom'][-1] = '/external/profile.json'
            runner.save(root / 'experiment.json', spec)
            with patch.object(runner, 'preflight') as preflight:
                with self.assertRaisesRegex(RuntimeError, 'mixed profile path not frozen'):
                    runner.verify_packet(root)
                preflight.assert_not_called()

    def test_mixed_raw_headroom_is_required_and_read_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            spec = {'workload': 'relational-mixed', 'retained_pool': {
                'device': '/mock-only', 'physical_bytes': 2000, 'capacity_bytes': 1000}}
            with self.assertRaisesRegex(RuntimeError, 'raw headroom evidence missing'):
                runner.raw_capacity(root, spec)
            spec['raw_headroom'] = {'required_bytes': 500, 'basis': 'fixture evidence'}
            for free in (499, 500):
                with self.subTest(free=free), \
                     patch.object(runner.subprocess, 'check_output', return_value=json.dumps({'free_bytes': free})) as read:
                    self.assertEqual(runner.raw_capacity(root, spec)['ready'], free >= 500)
                    self.assertEqual(read.call_args.args[0][3:],
                        [str(root / 'read_pool_headroom.py'), '/mock-only', '2000', '1000'])

    def test_mixed_effective_protocol_must_match_frozen_profile(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); _, protocol = self.mixed_packet(root)
            changed = {**protocol, 'warmup_seconds': 0}
            for engine in ('axiom', 'rocksdb'):
                runner.save(root / (engine + '-expected-config.json'), {'mixed_profile': changed})
            with patch.object(runner, 'preflight', return_value={'mixed_profile': changed}):
                with self.assertRaisesRegex(RuntimeError, 'mixed protocol differs'):
                    runner.verify_packet(root)

    def test_mixed_retained_control_uses_content_and_private_profile_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); spec, protocol = self.mixed_packet(root)
            prior = json.loads(json.dumps(spec))
            for command in prior['commands'].values():
                command[-1] = '/previous/relational_mixed_profile.json'
            configs = {'axiom': {'mixed_profile': protocol}, 'rocksdb': {'mixed_profile': protocol}}
            runner.save(root / 'comparison.json', {'state': 'PASS'})
            (root / 'rocksdb.jsonl').write_text('validated native output')
            with patch.object(runner, 'verify_packet', return_value=(prior, configs)), \
                 patch('validate_relational_mixed.validate', return_value={'status': 'PASS'}):
                self.assertFalse(runner.retained_rocksdb(root, spec, configs)['rerun'])
                drift = json.loads(json.dumps(configs))
                drift['rocksdb']['mixed_profile']['warmup_seconds'] = 0
                with self.assertRaisesRegex(RuntimeError, 'effective configuration differs'):
                    runner.retained_rocksdb(root, spec, drift)

    def test_linked_library_drift_rejected_before_preflight(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); library = root / 'lib.so'; library.write_bytes(b'qualified')
            runner.save(root / 'manifest.json', {'qualification': {'state': 'PASS'},
                        'files': {}, 'dynamic_libraries': {str(library): runner.digest(library)}})
            library.write_bytes(b'changed')
            with patch.object(runner, 'preflight') as preflight:
                with self.assertRaisesRegex(RuntimeError, 'linked library changed'):
                    runner.verify_packet(root)
                preflight.assert_not_called()

    def exercise_launch_failure(self, *, headroom=True, qualified=True, restore_failure=False):
        with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
            root = Path(directory)
            spec = {'workload': 'graph', 'retained_pool': {'device': '/dev/mocked-only'},
                    'commands': {'axiom': [sys.executable, '-c', 'raise SystemExit(7)']}}
            argv = ['runner', '--packet', str(root), '--unit', 'mocked-only.service']
            stack.enter_context(patch.object(sys, 'argv', argv))
            stack.enter_context(patch.object(runner, 'verify_packet', return_value=(spec, {})))
            stack.enter_context(patch.object(runner.fcntl, 'flock'))
            stack.enter_context(patch.object(runner.signal, 'signal'))
            stack.enter_context(patch.object(runner, 'check_service'))
            stack.enter_context(patch.object(runner, 'identity_idle'))
            stack.enter_context(patch.object(runner, 'capacity', return_value={'ready': headroom}))
            stack.enter_context(patch.object(runner, 'output', side_effect=lambda *args:
                str(os.getpid()) if args[0] == 'systemctl' and qualified else 'root:disk 660'))
            commands = []

            def privileged(command, **kwargs):
                commands.append(command)
                if restore_failure and 'root:disk' in command:
                    raise subprocess.CalledProcessError(1, command)
                return subprocess.CompletedProcess(command, 0)

            stack.enter_context(patch.object(runner.subprocess, 'run', side_effect=privileged))
            with self.assertRaises((RuntimeError, subprocess.CalledProcessError)):
                runner.main()
            status = json.loads((root / 'comparison.json').read_text())
            self.assertEqual(status['state'], 'FAILED')
            self.assertIn('state=EXITED', (root / 'tracked-service.status').read_text())
            if headroom and qualified:
                self.assertEqual(status['steps'][0]['returncode'], 7)
                self.assertIn(['sudo', '-n', 'chown', 'root:disk', '/dev/mocked-only'], commands)
                if restore_failure:
                    self.assertIn('cleanup_failure', status)
                else:
                    self.assertEqual(status['permission_restore'], 'PASS')
                    self.assertIn(['sudo', '-n', 'chmod', '0660', '/dev/mocked-only'], commands)
            else:
                self.assertEqual(commands, [])
                self.assertEqual(status['steps'], [])
            # A failed native arm may never silently become an automatic retry.
            with self.assertRaisesRegex(RuntimeError, 'already attempted'):
                runner.main()

    def test_native_failure_restores_permissions_and_refuses_retry(self):
        self.exercise_launch_failure()

    def test_capacity_failure_precedes_permission_change(self):
        self.exercise_launch_failure(headroom=False)

    def test_untracked_process_precedes_permission_change(self):
        self.exercise_launch_failure(qualified=False)

    def test_restoration_failure_leaves_terminal_status(self):
        self.exercise_launch_failure(restore_failure=True)

    def test_guarded_interrupt_signals_and_drains_owned_child_before_restore(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
            root = Path(directory)
            handlers, events = {}, []
            class Child:
                pid = os.getpid()  # Only /proc identity is read; no real signal.
                done = False
                signaled = False
                def poll(self): return -signal.SIGTERM if self.done else None
                def send_signal(self, signum):
                    self.signaled = True; events.append(('signal-child', signum))
                def wait(self):
                    events.append(('wait-child',))
                    if not self.signaled: handlers[signal.SIGTERM](signal.SIGTERM, None)
                    self.done = True; return -signal.SIGTERM
            child = Child()
            spec = {'workload': 'graph', 'retained_pool': {'device': '/dev/mocked-only'},
                    'commands': {'axiom': ['mocked-native']}}
            stack.enter_context(patch.object(sys, 'argv', ['runner', '--packet', str(root), '--unit', 'mocked-only.service']))
            stack.enter_context(patch.object(runner, 'verify_packet', return_value=(spec, {})))
            stack.enter_context(patch.object(runner.fcntl, 'flock'))
            stack.enter_context(patch.object(runner.signal, 'signal', side_effect=lambda sig, handler: handlers.update({sig: handler})))
            stack.enter_context(patch.object(runner, 'check_service'))
            stack.enter_context(patch.object(runner, 'identity_idle'))
            stack.enter_context(patch.object(runner, 'capacity', return_value={'ready': True}))
            stack.enter_context(patch.object(runner, 'output', side_effect=lambda *args:
                str(os.getpid()) if args[0] == 'systemctl' else 'root:disk 660'))
            stack.enter_context(patch.object(runner.subprocess, 'Popen', return_value=child))
            def privileged(command, **kwargs):
                if 'root:disk' in command:
                    self.assertTrue(child.done, 'permissions restored before native drain')
                    events.append(('restore-permissions',))
                return subprocess.CompletedProcess(command, 0)
            stack.enter_context(patch.object(runner.subprocess, 'run', side_effect=privileged))
            with self.assertRaises(InterruptedError): runner.main()
            self.assertEqual(events, [('wait-child',), ('signal-child', signal.SIGTERM),
                                      ('wait-child',), ('restore-permissions',)])
            receipt = json.loads((root / 'comparison.json').read_text())
            self.assertEqual(receipt['state'], 'STOPPED')
            self.assertEqual(receipt['permission_restore'], 'PASS')
            self.assertIn('state=EXITED', (root / 'tracked-service.status').read_text())


if __name__ == '__main__':
    unittest.main()
