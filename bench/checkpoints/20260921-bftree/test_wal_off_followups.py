"""No-engine/no-device tests for WAL-off serial-run admission."""
import json
import os
import pathlib
import tempfile
import unittest
from unittest.mock import patch

import follow_wal_off as follow


class Followups(unittest.TestCase):
    def headroom_fixture(self, root):
        arm = root / 'runs/A'
        bundle = root / 'rss80-result'
        arm.mkdir(parents=True)
        bundle.mkdir()
        (root / 'watchdog80g').mkdir()
        (root / 'campaign.json').write_text('{}')
        (arm / 'spec.json').write_text('{}')
        identity = dict(unit='bf.service', service_pid='987654321', service_start_ticks='123',
                        ycsb_pid='987654322', ycsb_start_ticks='124', started_utc='2026-09-21T21:46:06Z')
        final = dict(unit='final.service', service_pid='987654323', service_start_ticks='125',
                     started_utc='2026-09-21T22:24:56Z')
        receipt = dict(root=str(root), arm=str(arm), native_buffer_bytes=64 * 1024**3,
                       rss_limit_bytes=80 * 1024**3, arm_unit=identity['unit'],
                       watchdog_unit='watchdog.service', wrapper_pid='987654324',
                       campaign_sha256=follow.digest(root / 'campaign.json'),
                       spec_sha256=follow.digest(arm / 'spec.json'),
                       **{k: identity[k] for k in ('service_pid', 'service_start_ticks',
                                                   'ycsb_pid', 'ycsb_start_ticks')})
        (bundle / 'authorization.json').write_text(json.dumps(receipt))
        tracked = dict(identity, state='FAILED', native_exit='0',
                       error="RuntimeError('process RSS/HWM exceeded budget')")
        (arm / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in tracked.items()))
        (bundle / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in
            dict(final, state='EXITED', exit='0', validation='PASS').items()))
        result = dict(validation='PASS', scope='5B_WORKLOAD', engine='bftree', wal_enabled=False,
                      records=5000000000, transactions=1000000000, workload='A', logical_pair_bytes=142,
                      buffer_bytes=64 * 1024**3, rss_limit_bytes=80 * 1024**3,
                      memory_profile='buffer64g_rss80g_20260921')
        (bundle / 'WORKLOAD-VALIDATION.json').write_text(json.dumps(result))
        (bundle / 'campaign-status.json').write_text('{"state":"COMPLETE"}')
        (root / 'watchdog80g/campaign-status.json').write_text('{"state":"COMPLETE_REQUIRES_VALIDATION"}')
        plan = dict(bf_root=str(root), bf_result=str(bundle), bf_identity=identity,
                    bf_finalizer_identity=final, bf_authorization_sha256=follow.digest(bundle / 'authorization.json'))
        return arm, bundle, plan, tracked, result

    def test_headroom_accepts_only_full_authorized_result(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            arm, bundle, plan, tracked, result = self.headroom_fixture(root)
            with patch.object(follow, 'run') as command, patch.object(follow, 'live',
                    return_value={'MainPID': '0', 'ActiveState': 'inactive'}):
                follow.wait_bf(root, plan)
                self.assertEqual(command.call_count, 2)
                self.assertEqual(command.call_args.args[0], ['python3', bundle / 'validate_bftree.py', bundle])
                for key, value in (('wal_enabled', True), ('records', 200000000),
                                   ('transactions', 20000000), ('logical_pair_bytes', 32),
                                   ('buffer_bytes', 128 * 1024**3), ('rss_limit_bytes', 81 * 1024**3),
                                   ('scope', 'SMALL_DIAGNOSTIC_ONLY'), ('validation', 'FAIL')):
                    (bundle / 'WORKLOAD-VALIDATION.json').write_text(json.dumps(dict(result, **{key: value})))
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        follow.wait_bf(root, plan)

    def test_headroom_rejects_other_native_failure_and_replacement(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            arm, bundle, plan, tracked, result = self.headroom_fixture(root)
            with patch.object(follow, 'run'), patch.object(follow, 'live',
                    return_value={'MainPID': '0', 'ActiveState': 'inactive'}):
                for key, value in (('native_exit', '1'), ('state', 'STOPPED'),
                                   ('error', "RuntimeError('panic')"), ('service_pid', '987654325')):
                    (arm / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in
                        dict(tracked, **{key: value}).items()))
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        follow.wait_bf(root, plan)
                (arm / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in tracked.items()))
                (arm / 'spec.json').write_text('{"changed":true}')
                with self.assertRaisesRegex(RuntimeError, 'original run inputs changed'):
                    follow.wait_bf(root, plan)

    def test_headroom_waits_for_native_exit_without_launching(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            arm, bundle, plan, tracked, result = self.headroom_fixture(root)
            def current(unit, system=False):
                identity = plan['bf_identity'] if unit == 'bf.service' else plan['bf_finalizer_identity']
                return dict(MainPID=identity['service_pid'], ActiveState='active')
            with patch.object(follow, 'live', side_effect=current), patch.object(follow, 'run') as command, \
                    patch.object(follow.time, 'sleep', side_effect=RuntimeError('test wait')):
                with self.assertRaisesRegex(RuntimeError, 'test wait'):
                    follow.wait_bf(root, plan)
                command.assert_not_called()
                self.assertEqual(json.loads((root / 'campaign-status.json').read_text())['state'],
                                 'WAITING_FOR_BFTREE')

    def test_requested_order_is_executed_serially(self):
        for order in (['axiom', 'rocks', 'splinter'], ['axiom', 'splinter', 'rocks']):
            with self.subTest(order=order), tempfile.TemporaryDirectory() as directory:
                root = pathlib.Path(directory)
                axiom, rocks, splinter = (root / name for name in ('axiom', 'rocks', 'splinter'))
                for path in (axiom, rocks, splinter):
                    path.mkdir()
                for path in (axiom, splinter):
                    (path / 'launch.json').write_text(json.dumps(dict(unit=path.name + '.service',
                                                                    argv=['launch-' + path.name])))
                (rocks / 'prepared.json').write_text('{"argv":["launch-rocks"]}')
                (root / 'plan.json').write_text(json.dumps(dict(unit='queue.service', order=order,
                                                               rocks_build=str(root / 'build'))))
                completed_order = []
                def command(argv, cwd=None):
                    if len(argv) > 1 and pathlib.Path(argv[1]).name == 'prepare_wal_off_rocks.py':
                        return json.dumps(dict(root=str(rocks)))
                    if len(argv) > 1 and pathlib.Path(argv[1]).name == 'prepare_wal_off_splinter.py':
                        return json.dumps(dict(root=str(splinter)))
                    if argv == ['launch-rocks']:
                        return f'result_dir={rocks}\nunit=rocks.service'
                    return '{}'
                def child(_root, result, unit, engine, completed):
                    completed_order.append(engine)
                    return dict(validation='PASS')
                with patch.object(follow, 'AXIOM', axiom), patch.object(follow, 'wait_bf'), \
                        patch.object(follow, 'checked_build', return_value=root / 'build'), \
                        patch.object(follow, 'run', side_effect=command), \
                        patch.object(follow, 'wait_child', side_effect=child), \
                        patch.object(follow, 'live', return_value={'MainPID': str(os.getpid()), 'ActiveState': 'active'}), \
                        patch.object(follow.shutil, 'disk_usage') as usage:
                    usage.return_value.free = 2 * 1024**4
                    follow.inside(root)
                    self.assertEqual(completed_order, order)
                    self.assertEqual(json.loads((root / 'campaign-status.json').read_text())['state'], 'COMPLETE')
        with self.assertRaises(RuntimeError):
            follow.checked_order(dict(order=['axiom', 'rocks', 'rocks']))

    def test_only_qualified_completed_build_can_be_reused(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(follow, 'run') as command:
            root = pathlib.Path(directory)
            valid = dict(state='PASS', root=str(root), wal_disabled_supported=True,
                         cache_bytes=65536, core_rebuilt=False, native_rebuilt=False)
            (root / 'build-summary.json').write_text(json.dumps(valid))
            self.assertEqual(follow.checked_build(root), root)
            self.assertEqual(command.call_count, 2)
            for change in ({'state': 'FAIL'}, {'root': '/different/build'},
                           {'wal_disabled_supported': False}, {'cache_bytes': 0},
                           {'core_rebuilt': True}, {'native_rebuilt': True}):
                (root / 'build-summary.json').write_text(json.dumps(dict(valid, **change)))
                with self.subTest(change=change), self.assertRaises(RuntimeError):
                    follow.checked_build(root)

    def test_exact_successful_bftree_only(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            arm = root / 'runs/A'
            arm.mkdir(parents=True)
            identity = dict(unit='bf.service', service_pid='987654321', service_start_ticks='123')
            status = dict(identity, state='EXITED', exit='0', validation='PASS')
            plan = dict(bf_identity=identity, bf_controller_unit='controller.service', bf_root=str(root))
            valid = dict(validation='PASS', scope='5B_WORKLOAD', wal_enabled=False,
                         records=5000000000, transactions=1000000000, workload='A', logical_pair_bytes=142)
            (root / 'campaign-status.json').write_text('{"state":"COMPLETE"}')
            (arm / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in status.items()))
            with patch.object(follow, 'BF', pathlib.Path('/not-the-selected-predecessor')), patch.object(follow, 'run') as command, \
                    patch.object(follow, 'live', return_value={'MainPID': '0', 'ActiveState': 'inactive'}):
                (arm / 'WORKLOAD-VALIDATION.json').write_text(json.dumps(valid))
                follow.wait_bf(root, plan)
                command.assert_called_once()
                for key, value in (('wal_enabled', True), ('records', 200000000),
                                   ('transactions', 20000000), ('logical_pair_bytes', 32),
                                   ('scope', 'SMALL_DIAGNOSTIC_ONLY'), ('validation', 'FAIL')):
                    (arm / 'WORKLOAD-VALIDATION.json').write_text(json.dumps(dict(valid, **{key: value})))
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        follow.wait_bf(root, plan)
                for key, value in (('service_pid', '987654322'), ('state', 'FAILED'),
                                   ('exit', '143'), ('validation', 'FAIL')):
                    changed = dict(status, **{key: value})
                    (arm / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in changed.items()))
                    with self.subTest(key=key), self.assertRaises(RuntimeError):
                        follow.wait_bf(root, plan)

    def test_followup_requires_wal_off_counts_cache_and_terminal_state(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            status = dict(unit='child.service', state='EXITED', exit='0', validation='PASS',
                          permission_restore='PASS', service_pid='987654321',
                          ycsb_pid='987654322', wrapper_pid='987654323')
            (root / 'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k, v in status.items()))
            with patch.object(follow, 'run'), patch.object(follow, 'live',
                    return_value={'MainPID': '0', 'ActiveState': 'inactive'}):
                for engine in ('axiom', 'splinter', 'rocks'):
                    good = dict(validation='PASS', wal_enabled=False, records=5000000000,
                                transactions=1000000000, workload='A', engine=engine,
                                cache_capacity_bytes=6442450944 if engine == 'splinter' else 65536)
                    (root / 'summary.json').write_text(json.dumps(good))
                    self.assertEqual(follow.checked_success(root, 'child.service', engine), good)
                    for key, value in (('wal_enabled', True), ('records', 1000000),
                                       ('cache_capacity_bytes', 0), ('transactions', 100000),
                                       ('workload', 'B'), ('validation', 'FAIL')):
                        (root / 'summary.json').write_text(json.dumps(dict(good, **{key: value})))
                        with self.subTest(engine=engine, key=key), self.assertRaises(RuntimeError):
                            follow.checked_success(root, 'child.service', engine)


if __name__ == '__main__':
    unittest.main()
