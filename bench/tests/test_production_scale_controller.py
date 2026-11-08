import copy
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
import run_production_scale as controller


class ControllerTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)

    def test_shutdown_preflight_refuses_active_enabled_or_unknown(self):
        for fields, reject in [
            ('LoadState=not-found\nActiveState=inactive\n', False),
            ('LoadState=loaded\nActiveState=inactive\nUnitFileState=disabled\nMainPID=0\n', False),
            ('LoadState=loaded\nActiveState=active\nUnitFileState=transient\nMainPID=0\n', True),
            ('LoadState=loaded\nActiveState=inactive\nUnitFileState=enabled\nMainPID=0\n', True),
            ('', True),
        ]:
            def run(args, **kwargs):
                return subprocess.CompletedProcess(args, 0, fields, '')
            with self.subTest(fields=fields):
                if reject:
                    with self.assertRaises(RuntimeError):
                        controller.require_no_shutdown_timer(run, self.root / 'absent')
                else:
                    controller.require_no_shutdown_timer(run, self.root / 'absent')
        (self.root / 'scheduled').touch()
        with self.assertRaisesRegex(RuntimeError, 'scheduled'):
            controller.require_no_shutdown_timer(run, self.root / 'scheduled')

    def test_preflight_refuses_old_boot_partial_growth_and_changed_catalog(self):
        catalog = {'nodes': {'db': {'size': 1}}}
        plan = dict(machine_shutdown_allowed=False, serial='S', physical_bytes=3750000000000,
                    pool_bytes=2199023255552, argv=['/ycsb', '-p', 'axiom.storage_namespace=db',
                    '-p', 'axiom.storage_backend=raw', '-p', 'axiom.storage_path=/dev/nvme2n1'])
        receipt = dict(state='PASS', boot_id='current', shutdown_cancellation_verified=True,
                       binary_sha256='binary', records=1000000000, namespace='db',
                       keyspace_state='KNOWN_CONTIGUOUS', catalog_sha256=controller.catalog_digest(catalog),
                       serial='S', physical_bytes=3750000000000, pool_bytes=2199023255552)
        controller.validate_preflight(plan, receipt, 'current', 'binary', catalog)
        for change in [dict(boot_id='old'), dict(keyspace_state='PARTIAL_GROWTH'),
                       dict(records=5000000000), dict(binary_sha256='other'),
                       dict(catalog_sha256='changed'), dict(serial='other'),
                       dict(shutdown_cancellation_verified=False)]:
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                controller.validate_preflight(plan, dict(receipt, **change), 'current', 'binary', catalog)

    def test_profile_refuses_resource_drift_and_unsealed_inputs(self):
        argv = [str(self.root / 'bin/ycsb'), '-db', 'axiom', '-threads', '96',
                '-P', str(self.root / 'workload.properties'), '-p', 'runthreadcount=96',
                '-p', 'loadthreadcount=16', '-p', 'axiom.memtable_pipeline_budget_bytes=637534208']
        plan = dict(argv=argv, hold_seconds=10800, total_wall_seconds=86400)
        controller.validate_profile(plan, argv, self.root)
        for old, new in [('96', '95'), ('runthreadcount=96', 'runthreadcount=32'),
                         ('axiom.memtable_pipeline_budget_bytes=637534208', 'axiom.memtable_pipeline_budget_bytes=100000'),
                         (str(self.root / 'bin/ycsb'), '/other/ycsb'),
                         (str(self.root / 'workload.properties'), '/other/properties')]:
            candidate = copy.deepcopy(plan)
            candidate['argv'][candidate['argv'].index(old)] = new
            with self.subTest(old=old), self.assertRaises(RuntimeError):
                controller.validate_profile(candidate, argv, self.root)

    def test_native_process_failure_and_completion_contract(self):
        fake = self.root / 'fake-native.py'
        fake.write_text('''#!/usr/bin/env python3
import json,sys,time
from pathlib import Path
p={sys.argv[i+1].split('=',1)[0]:sys.argv[i+1].split('=',1)[1] for i,a in enumerate(sys.argv) if a=='-p'}
mode=p['fixture.mode'];path=Path(p['growth.output']);records=int(p['recordcount']);count=int(p['growth.records'])
rows=[dict(event='growth_config',records_before=records,insert_count=count,clients=96)]
if mode!='missing': rows.append(dict(event='growth_complete',valid=mode!='invalid',completed=count,elapsed_us=1000,cleanup_us=20,records_after=records+count))
path.write_text(''.join(json.dumps(r)+'\\n' for r in rows))
print('AXIOM_CONFIG fixture')
print('[axiom-ycsb-read-failures] not_found=0 get_error=0 decode_error=0')
print('[axiom-storage] phase=settled allocated_bytes=100 peak_allocated_bytes=120 usable_bytes=1000')
time.sleep(0.1)
sys.exit(11 if mode=='exit' else 0)
''')
        fake.chmod(0o755)
        for mode in ('valid', 'invalid', 'missing', 'exit'):
            out = self.root / mode
            out.mkdir()
            plan = dict(argv=[str(fake), '-p', 'runthreadcount=96', '-p', 'fixture.mode=' + mode],
                        expected_configuration='AXIOM_CONFIG fixture')
            updates = []
            stages = controller.NativeStages(plan, out, {}, lambda **d: updates.append(d), time.monotonic() + 30)
            with self.subTest(mode=mode):
                if mode == 'valid':
                    summary = stages(1000000000, 'grow-5b', inserts=4000000000)
                    self.assertEqual(summary['records_after'], 5000000000)
                    self.assertEqual(summary['counters'], {'INSERT': 4000000000})
                    self.assertTrue((out / 'grow-5b-summary.json').exists())
                else:
                    with self.assertRaises(RuntimeError):
                        stages(1000000000, 'grow-5b', inserts=4000000000)
                    self.assertFalse((out / 'grow-5b-summary.json').exists())
                self.assertIsNone(stages.child)
                self.assertTrue((out / 'grow-5b.log').exists())
                self.assertTrue((out / 'grow-5b-growth.jsonl').exists())

    def test_mixed_resume_rejects_unknown_keyspace_identity_and_budget_drift(self):
        previous = dict(unit='old.service', campaign_end_unix=100, workload_deadline_utc='deadline',
                        argv=['/old/ycsb', '-p', 'axiom.storage_namespace=db', '-p', 'recordcount=1000000000'])
        plan = dict(previous, unit='new.service', records=5000000000, resume_profile='M0')
        growth = dict(records_before=1000000000, records_after=5000000000,
                      growth=dict(valid=True, records_after=5000000000, completed=4000000000))
        prior = dict(state='FAILED', error="RuntimeError('controller interrupted by signal 15')",
                     unit='old.service', controller_pid=42, controller_start_ticks='123',
                     phase='a-final-5b', records_before=5000000000, campaign_end_unix=100,
                     completed_stages=[growth], database_preserved=True)
        receipt = dict(previous_unit='old.service', previous_controller_pid=42,
                       previous_controller_start_ticks='123', records=5000000000)
        self.assertEqual(controller.validate_resume(plan, receipt, prior, previous, growth), 5000000000)
        for target, change in [(0, dict(campaign_end_unix=101)), (0, dict(records=10000000000)),
                               (0, dict(environment={'MALLOC_ARENA_MAX': '1'})),
                               (1, dict(previous_controller_pid=43)),
                               (2, dict(phase='grow-5b')), (2, dict(state='RUNNING')),
                               (2, dict(completed_stages=[])),
                               (4, dict(growth=dict(valid=False, records_after=5000000000, completed=1)))]:
            values = copy.deepcopy([plan, receipt, prior, previous, growth])
            values[target].update(change)
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                controller.validate_resume(*values)

    def test_mixed_resume_at_5b_and_10b_preserves_remaining_budget_and_sequence(self):
        for records in (5000000000, 10000000000):
            calls = []
            budget = iter([100, 95.9])
            controller.run_resumed_mixed(lambda *a, **k: calls.append((a, k)), records, lambda: next(budget))
            self.assertEqual(calls, [((records, 'mixed-handoff-verify'), {'verify': True}),
                                    ((records, 'mixed-final-' + str(records // 1000000000) + 'b'),
                                     {'seconds': 95, 'profile': 'M0'}),
                                    ((records, 'final-reopen'), {'verify': True})])
        with self.assertRaises(RuntimeError):
            controller.run_resumed_mixed(lambda *a, **k: self.fail('expired stage launched'), 5000000000, lambda: 0)


if __name__ == '__main__':
    unittest.main()
