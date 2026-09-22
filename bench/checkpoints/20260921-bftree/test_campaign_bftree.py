#!/usr/bin/env python3
"""Pure controller/validator regression checks: no services or benchmark writes."""
import copy
import json
import pathlib
import tempfile
import types
import unittest
from unittest.mock import patch

import campaign_bftree as campaign
from validate_bftree import MIX, OPERATIONS, HEADROOM_MEMORY_PROFILE, check, validate_mix


def valid_plan():
    return dict(order=list('ABCDEF'), operations=OPERATIONS.copy(), records=5000000000, clients=96,
        buffer_bytes=4294967296, page_bytes=16384, rss_limit_bytes=campaign.RSS_LIMIT,
        wal_backend='Std', data_backend='StdDirect', wal_enabled=True, snapshot_on_close=False,
        snapshot_support=False, min_record_bytes=4, max_record_bytes=2048,
        wal_segment_bytes=32768, wal_flush_us=10, timer_slack_ns=50000,
        start_free_bytes=campaign.START_FREE, disk_reserve_bytes=campaign.DISK_RESERVE,
        tag='abcd1234', unit='axiom-ycsb-native-calibration-bftree-sweep-abcd1234.service',
        retire_validated_predecessor_payload=True, retain_final_payload=True)


class CampaignTests(unittest.TestCase):
    def test_paper_ratio_profile_requires_patch_and_preserves_workload(self):
        baseline = valid_plan()
        baseline.update(comparison_profile=campaign.WAL_OFF_PROFILE, order=['A'], wal_enabled=False,
                        start_free_bytes=campaign.WAL_OFF_START_FREE, data_backend='IoUringBlocking')
        plan = dict(baseline, memory_profile=campaign.PAPER_MEMORY_PROFILE,
                    buffer_bytes=222 * 1024**3, rss_limit_bytes=236 * 1024**3,
                    native_patches=['scan_clean_mini_base', 'thread_local_io_rings', 'aligned_buffer_capacity'])
        campaign.validate_plan(plan)
        old = campaign.properties('A', pathlib.Path('/owned/database'), baseline)
        new = campaign.properties('A', pathlib.Path('/owned/database'), plan)
        self.assertEqual({k: v for k, v in new.items() if old[k] != v},
                         {'bftree.buffer_bytes': 222 * 1024**3})
        with self.assertRaisesRegex(RuntimeError, 'capacity patch missing'):
            campaign.validate_plan(dict(plan, native_patches=[]))
        self.assertIsNone(campaign.budget_problem(236 * 1024**3, 0, 10**15, 10**15, 236 * 1024**3))
        self.assertIn('RSS', campaign.budget_problem(236 * 1024**3 + 1, 0, 10**15, 10**15, 236 * 1024**3))
        for buffer_bytes in (33554432, 64 * 1024**3):
            with patch.object(campaign, 'check_gate', return_value=dict(buffer_bytes=buffer_bytes,
                              native_patches=plan['native_patches'])):
                with self.assertRaisesRegex(RuntimeError, 'non-power-of-two correctness gate'):
                    campaign.prepare(pathlib.Path('/unused'), wal_enabled=False, buffer_gib=222)

    def test_explicit_larger_profiles_change_only_buffer_setting(self):
        baseline = valid_plan()
        baseline.update(comparison_profile=campaign.WAL_OFF_PROFILE, order=['A'], wal_enabled=False,
                        start_free_bytes=campaign.WAL_OFF_START_FREE, data_backend='IoUringBlocking')
        for gib, profile in ((8, campaign.LARGER_MEMORY_PROFILE), (64, campaign.HIGH_MEMORY_PROFILE)):
            with self.subTest(gib=gib):
                buffer_bytes, rss_limit = campaign.MEMORY_PROFILES[profile]
                plan = dict(baseline, memory_profile=profile,
                            buffer_bytes=buffer_bytes, rss_limit_bytes=rss_limit)
                campaign.validate_plan(plan)
                old = campaign.properties('A', pathlib.Path('/owned/database'), baseline)
                new = campaign.properties('A', pathlib.Path('/owned/database'), plan)
                self.assertEqual({key: value for key, value in new.items() if old[key] != value},
                                 {'bftree.buffer_bytes': gib * 1024**3})
                self.assertEqual(rss_limit - buffer_bytes, campaign.RSS_LIMIT - 4 * 1024**3)
                for change in ({'memory_profile': campaign.DEFAULT_MEMORY_PROFILE},
                               {'memory_profile': 'unapproved'}, {'rss_limit_bytes': campaign.RSS_LIMIT},
                               {'rss_limit_bytes': 2**50}, {'buffer_bytes': 6 * 1024**3},
                               {'wal_enabled': True}, {'comparison_profile': None, 'order': list('ABCDEF')}):
                    with self.subTest(change=change), self.assertRaises(RuntimeError):
                        campaign.validate_plan(dict(plan, **change))
                self.assertIsNone(campaign.budget_problem(rss_limit, 0, 10**15, 10**15, rss_limit))
                self.assertIn(f'{rss_limit / 1024**3:.1f} GiB',
                              campaign.budget_problem(rss_limit + 1, 0, 10**15, 10**15, rss_limit))
        with self.assertRaisesRegex(RuntimeError, 'unapproved RSS'):
            campaign.budget_problem(0, 0, 10**15, 10**15, 2**50)

    def test_larger_arms_inherit_plan_budget(self):
        for profile in (campaign.LARGER_MEMORY_PROFILE, campaign.HIGH_MEMORY_PROFILE):
            with self.subTest(profile=profile), tempfile.TemporaryDirectory(prefix='bftree-large-arm-test-') as directory:
                root = pathlib.Path(directory)
                (root / 'runs').mkdir()
                scratch = root / 'private-test-scratch'
                scratch.mkdir()
                for name in ('ycsb', 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh'):
                    (root / name).write_text('unit-test-only\n')
                buffer_bytes, rss_limit = campaign.MEMORY_PROFILES[profile]
                plan = valid_plan()
                plan.update(comparison_profile=campaign.WAL_OFF_PROFILE, order=['A'], wal_enabled=False,
                            start_free_bytes=campaign.WAL_OFF_START_FREE,
                            memory_profile=profile, buffer_bytes=buffer_bytes, rss_limit_bytes=rss_limit,
                            binary_sha256=campaign.digest(root / 'ycsb'),
                            upstream_commit='test-only', native_patches=[], durability='test-only')
                with patch.object(campaign, 'verify_hashes'), \
                        patch.object(campaign.shutil, 'disk_usage', return_value=types.SimpleNamespace(free=10**15)), \
                        patch.object(campaign.tempfile, 'mkdtemp', return_value=str(scratch)):
                    arm, spec, launch = campaign.prepare_arm(root, plan, 'A', None)
                self.assertEqual(spec['buffer_bytes'], buffer_bytes)
                self.assertEqual(spec['rss_limit_bytes'], rss_limit)
                self.assertEqual(spec['memory_profile'], profile)
                self.assertIn(f'bftree.buffer_bytes={buffer_bytes}\n', (arm / 'workload.properties').read_text())
                self.assertTrue(launch)

    def test_prepare_rejects_unapproved_memory_or_logged_large_buffers_before_gate(self):
        self.assertEqual(campaign.BUFFER_PROFILES,
                         {4: campaign.DEFAULT_MEMORY_PROFILE, 8: campaign.LARGER_MEMORY_PROFILE,
                          64: campaign.HIGH_MEMORY_PROFILE, 222: campaign.PAPER_MEMORY_PROFILE})
        with patch.object(campaign, 'check_gate', side_effect=AssertionError('unexpected gate access')):
            for gib in (0, 6, 16, 32, 128, 256, True, 64.0):
                with self.subTest(gib=gib), self.assertRaisesRegex(RuntimeError, 'unsupported buffer'):
                    campaign.prepare(pathlib.Path('/unused'), wal_enabled=False, buffer_gib=gib)
            for gib in (8, 64, 222):
                with self.subTest(gib=gib), self.assertRaisesRegex(RuntimeError, 'requires WAL-off A'):
                    campaign.prepare(pathlib.Path('/unused'), wal_enabled=True, buffer_gib=gib)

    def test_preallocated_wal_off_A_contract(self):
        plan = valid_plan()
        plan.update(comparison_profile=campaign.WAL_OFF_PROFILE, order=['A'], wal_enabled=False,
                    preallocate_bytes=campaign.PREALLOCATED_5B_BYTES,
                    start_free_bytes=campaign.PREALLOCATED_5B_BYTES + campaign.DISK_RESERVE)
        campaign.validate_plan(plan)
        self.assertEqual(campaign.properties('A', pathlib.Path('/owned/database'), plan)
                         ['bftree.preallocate_bytes'], campaign.PREALLOCATED_5B_BYTES)
        for change in ({'preallocate_bytes': -1}, {'preallocate_bytes': True},
                       {'preallocate_bytes': 4096}, {'preallocate_bytes': campaign.PREALLOCATED_5B_BYTES * 2},
                       {'start_free_bytes': campaign.WAL_OFF_START_FREE}, {'wal_enabled': True}):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                campaign.validate_plan(dict(plan, **change))

    def test_explicit_wal_off_A_profile(self):
        plan = valid_plan()
        plan.update(comparison_profile=campaign.WAL_OFF_PROFILE, order=['A'], wal_enabled=False,
                    start_free_bytes=campaign.WAL_OFF_START_FREE, data_backend='IoUringBlocking')
        campaign.validate_plan(plan)
        props = campaign.properties('A', pathlib.Path('/owned/database'), plan)
        self.assertEqual(props['bftree.wal_enabled'], 'false')
        self.assertEqual(props['fieldlength'], 120)
        self.assertEqual(props['recordcount'], 5000000000)
        self.assertEqual(props['operationcount'], 1000000000)
        for change in ({'order': list('ABCDEF')}, {'wal_enabled': True},
                       {'diagnostic_pair_bytes': 32}, {'start_free_bytes': campaign.START_FREE}):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                campaign.validate_plan(dict(plan, **change))

    def test_exact_workload_contract(self):
        campaign.validate_plan(valid_plan())
        for key, bad in (('records', 100000000), ('clients', 64), ('snapshot_on_close', True),
                         ('snapshot_support', True), ('page_bytes', 4096),
                         ('min_record_bytes', 143), ('max_record_bytes', 141),
                         ('wal_enabled', False), ('wal_backend', 'StdDirect'),
                         ('data_backend', 'Std'), ('data_backend', 'IoUringPolling'),
                         ('rss_limit_bytes', 2**50),
                         ('order', list('ACDEF')), ('retain_final_payload', False)):
            config = copy.deepcopy(valid_plan())
            config[key] = bad
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                campaign.validate_plan(config)
        config = copy.deepcopy(valid_plan())
        config['operations']['E'] = 1000000000
        with self.assertRaises(RuntimeError):
            campaign.validate_plan(config)

    def test_profiles_counts_and_no_snapshot(self):
        for letter in 'ABCDEF':
            props = campaign.properties(letter, pathlib.Path('/some/owned/database'), valid_plan())
            self.assertEqual(props['operationcount'], OPERATIONS[letter])
            self.assertEqual(props['recordcount'], 5000000000)
            self.assertEqual(props['loadthreadcount'], 96)
            self.assertEqual(props['runthreadcount'], 96)
            self.assertEqual(props['bftree.snapshot_on_close'], 'false')
            self.assertEqual(props['bftree.wal_backend'], 'Std')
            self.assertEqual(props['bftree.data_backend'], 'StdDirect')
            self.assertEqual(props['requestdistribution'], 'latest' if letter == 'D' else 'zipfian')
            self.assertAlmostEqual(sum(props[k] for k in ('readproportion', 'updateproportion',
                'insertproportion', 'scanproportion', 'readmodifywriteproportion')), 1)

    def test_gated_geometry_propagates_without_changing_workload(self):
        plan = valid_plan()
        plan.update(page_bytes=32768, min_record_bytes=142, max_record_bytes=142)
        campaign.validate_plan(plan)
        for letter in 'ABCDEF':
            database = pathlib.Path('/some/owned/database')
            legacy = campaign.properties(letter, database, valid_plan())
            candidate = campaign.properties(letter, database, plan)
            expected = {'bftree.page_bytes': 32768, 'bftree.min_record_bytes': 142,
                        'bftree.max_record_bytes': 142}
            self.assertEqual({k: v for k, v in candidate.items() if legacy[k] != v}, expected)
        plan['min_record_bytes'] = 4
        with self.assertRaisesRegex(RuntimeError, 'record-size bounds'):
            campaign.validate_plan(plan)

    def test_gated_backend_propagates_without_changing_workload(self):
        plan = valid_plan()
        plan['data_backend'] = 'IoUringBlocking'
        campaign.validate_plan(plan)
        for letter in 'ABCDEF':
            database = pathlib.Path('/some/owned/database')
            legacy = campaign.properties(letter, database, valid_plan())
            candidate = campaign.properties(letter, database, plan)
            self.assertEqual({k: v for k, v in candidate.items() if legacy[k] != v},
                             {'bftree.data_backend': 'IoUringBlocking'})

    def test_no_whole_service_memory_cap(self):
        command = campaign.service_command('some.service', pathlib.Path('/exact/root'), ['script'], 10)
        self.assertFalse(any('MemoryMax' in item or 'MemoryHigh' in item or 'MemorySwapMax' in item
                             for item in command))
        self.assertIn('--property=KillMode=control-group', command)

    def test_process_rss_and_disk_budgets(self):
        self.assertIsNone(campaign.budget_problem(campaign.RSS_LIMIT, 0, campaign.DISK_RESERVE,
                                                  campaign.ROOT_RESERVE))
        self.assertIn('RSS', campaign.budget_problem(campaign.RSS_LIMIT + 1, 0, 10**15, 10**15))
        self.assertIn('swapped', campaign.budget_problem(0, 4096, 10**15, 10**15))
        self.assertIn('NVMe1', campaign.budget_problem(0, 0, campaign.DISK_RESERVE - 1, 10**15))
        self.assertIn('root', campaign.budget_problem(0, 0, 10**15, campaign.ROOT_RESERVE - 1))

    def test_call_and_transaction_accounting(self):
        for letter in 'ABCDEF':
            counts = {k: int(v * OPERATIONS[letter]) for k, v in MIX[letter].items()}
            validate_mix(letter, OPERATIONS[letter], sum(counts.values()), counts)
        with self.assertRaises(ValueError):
            validate_mix('F', 1000000000, 1000000000, {'READ': 1000000000, 'UPDATE': 500000000})
        with self.assertRaises(ValueError):
            validate_mix('F', 1000000000, 1000000000, {'READ': 500000000, 'UPDATE': 500000000})
        with self.assertRaises(ValueError):
            validate_mix('C', 500000000, 500000000, {'READ': 499999999, 'UPDATE': 1})

    def test_unowned_scratch_is_rejected(self):
        for name in ('/', '/mnt/nvme1', '/home/ubuntu', '/mnt/nvme1/axiom-native-pilot.54fQAzHU'):
            with self.subTest(name=name), self.assertRaises(RuntimeError):
                campaign.validate_scratch(dict(database=name + '/database'), pathlib.Path(name))

    def test_failed_predecessor_cannot_delete_or_advance(self):
        with tempfile.TemporaryDirectory(prefix='bftree-controller-unit-') as directory:
            root = pathlib.Path(directory)
            (root / 'tracked-service.status').write_text('state=FAILED\nvalidation=FAIL\n')
            with patch.object(campaign, 'live', side_effect=AssertionError('unexpected service check')):
                with self.assertRaises(RuntimeError):
                    campaign.completed(root, dict(unit='some.service'))
            with patch.object(campaign, 'completed', side_effect=RuntimeError('failed predecessor')):
                with patch.object(campaign.os, 'unlink', side_effect=AssertionError('unwanted deletion')):
                    with self.assertRaises(RuntimeError):
                        campaign.retire_payload(root, {})

    def test_stop_requires_exact_live_identity(self):
        with tempfile.TemporaryDirectory(prefix='bftree-controller-stop-') as directory:
            root = pathlib.Path(directory)
            tracked = dict(unit='expected.service', service_pid='99', service_start_ticks='123',
                           started_utc='2026-09-21T00:00:00Z')
            with patch.object(campaign, 'same_process', return_value=False):
                with self.assertRaises(RuntimeError):
                    campaign.stop_arm(root, dict(unit='expected.service'), tracked, 'test', {})
            self.assertFalse((root / 'STOP-REQUEST.json').exists())

    def test_full_validation_for_each_workload_without_running_a_database(self):
        cases = [('workload', letter, geometry, None) for letter in 'ABCDEF'
                 for geometry in (None, (16384, 4, 2048), (32768, 142, 142))]
        cases.append(('tuning', 'A', (32768, 142, 142), None))
        cases.append(('screen', 'A', (16384, 4, 2048), None))
        cases.append(('screen', 'A', (32768, 32, 142), 32))
        cases = [(*case, True) for case in cases]
        cases.extend((kind, 'A', (16384, 4, 2048), diagnostic, False)
                     for kind, diagnostic in (('workload', None), ('screen', None), ('screen', 32)))
        cases = [(*case, 0) for case in cases]
        cases.extend((kind, 'A', (16384, 4, 2048), None, False, reserve)
                     for kind, reserve in (('screen', 64 * 1024**3),
                                           ('workload', campaign.PREALLOCATED_5B_BYTES)))
        cases = [(*case, campaign.DEFAULT_MEMORY_PROFILE) for case in cases]
        cases.append(('workload', 'A', (16384, 4, 2048), None, False,
                      campaign.PREALLOCATED_5B_BYTES, campaign.LARGER_MEMORY_PROFILE))
        cases.append(('workload', 'A', (16384, 4, 2048), None, False,
                      campaign.PREALLOCATED_5B_BYTES, campaign.HIGH_MEMORY_PROFILE))
        cases.append(('workload', 'A', (16384, 4, 2048), None, False,
                      campaign.PREALLOCATED_5B_BYTES, HEADROOM_MEMORY_PROFILE))
        cases.append(('workload', 'A', (16384, 4, 2048), None, False,
                      campaign.PREALLOCATED_5B_BYTES, campaign.PAPER_MEMORY_PROFILE))
        for kind, letter, geometry, diagnostic, wal_enabled, preallocation, memory_profile in cases:
            with self.subTest(kind=kind, letter=letter, geometry=geometry, diagnostic=diagnostic, wal_enabled=wal_enabled), tempfile.TemporaryDirectory(prefix='bftree-result-unit-') as directory:
                root = pathlib.Path(directory)
                database = str(root / 'database')
                count = 20000000 if kind == 'screen' else 50000000 if kind == 'tuning' else OPERATIONS[letter]
                records = 200000000 if kind == 'screen' else 500000000 if kind == 'tuning' else 5000000000
                calls = {k: int(v * count) for k, v in MIX[letter].items()}
                buffer_bytes, rss_limit = campaign.MEMORY_PROFILES[memory_profile]
                hwm_kib = (buffer_bytes + 1024**3) // 1024 if memory_profile != campaign.DEFAULT_MEMORY_PROFILE else 4194304
                if memory_profile == HEADROOM_MEMORY_PROFILE:
                    hwm_kib = 70 * 1024**2  # Above old67.3, below authorized80; native buffer still64.
                spec = dict(kind=kind, workload=letter, records=records,
                    transactions=count, clients=96, snapshot_on_close=False, wal_backend='Std',
                    rss_limit_bytes=rss_limit, upstream_commit='test-commit',
                    native_patches=['scan_clean_mini_base'], database=database, durability='test-only',
                    timer_slack_ns=50000)
                if memory_profile != campaign.DEFAULT_MEMORY_PROFILE:
                    spec.update(memory_profile=memory_profile, buffer_bytes=buffer_bytes)
                if geometry is not None:
                    spec['snapshot_support'] = False
                    spec.update(page_bytes=geometry[0], min_record_bytes=geometry[1], max_record_bytes=geometry[2])
                    spec['data_backend'] = 'IoUringBlocking'
                    spec['native_patches'].append('thread_local_io_rings')
                if diagnostic is not None:
                    spec['diagnostic_pair_bytes'] = diagnostic
                if memory_profile == campaign.PAPER_MEMORY_PROFILE:
                    spec['native_patches'].append('aligned_buffer_capacity')
                if not wal_enabled:
                    spec['wal_enabled'] = False
                if preallocation:
                    spec['preallocate_bytes'] = preallocation
                (root / 'spec.json').write_text(json.dumps(spec))
                (root / 'tracked-service.status').write_text('timer_slack_ns=50000\n')
                summary = dict(validation='PASS', steps=[dict(hwm_kib=hwm_kib)],
                               storage={'database': {}, 'database.wal': {}})
                if not wal_enabled:
                    summary['storage'].pop('database.wal')
                if preallocation:
                    summary['storage']['database'] = dict(bytes=preallocation, allocated_bytes=preallocation)
                (root / 'summary.json').write_text(json.dumps(summary))
                config = dict(commit='test-commit', patches=','.join(spec['native_patches']),
                    buffer_bytes=buffer_bytes, page_bytes=16384, wal='enabled',
                    wal_segment_bytes=32768, wal_flush_us=10, wal_commit='wait_for_write',
                    wal_fsync_per_commit='false', data_backend=spec.get('data_backend', 'StdDirect'), wal_backend='Std',
                    snapshot_on_close='false', snapshot_backend='Std',
                    crash_wal_recovery='upstream_incomplete', path=database,
                    data_direct_io='true', wal_direct_io='false')
                if geometry is not None:
                    config['snapshot_support'] = 'false'
                    config.update(page_bytes=geometry[0], min_record_bytes=geometry[1], max_record_bytes=geometry[2])
                if diagnostic is not None:
                    config.update(diagnostic_pair_bytes=32, field_payload_bytes=10)
                if not wal_enabled:
                    config.update(wal='disabled', wal_commit='none', crash_wal_recovery='disabled')
                if preallocation:
                    config['preallocate_bytes'] = preallocation
                log = ['Load threads: 96', 'BFTREE_CONFIG ' + ' '.join(f'{k}={v}' for k, v in config.items()),
                    f'1000 sec: {records} operations; [INSERT: Count={records}]',
                    f'Load operations(ops): {records}', 'Load runtime(sec): 1000',
                    f'Load throughput(ops/sec): {records / 1000}', 'Load-to-run transition(sec): 0', 'Run threads: 96',
                    f'1000 sec: {sum(calls.values())} operations; ' + ' '.join(f'[{k}: Count={v}]' for k, v in calls.items()),
                    f'Run operations(ops): {count}', 'Run runtime(sec): 1000',
                    f'Run throughput(ops/sec): {count / 1000}', 'Run cleanup(sec): 0.01',
                    'BFTREE_CLOSE_BEGIN', 'BFTREE_SNAPSHOT_SKIPPED reason=explicit_disposable_benchmark',
                    f"BFTREE_STATS reads={calls.get('READ', 0)} missing=0 "
                    f"puts={records + calls.get('UPDATE', 0) + calls.get('INSERT', 0)} "
                    f"scans={calls.get('SCAN', 0)} deletes=0 clean_snapshot=false errors=0"]
                if preallocation:
                    log.insert(1, f'BFTREE_PREALLOCATE bytes={preallocation} initial_bytes=20480 '
                                  f'allocated_bytes={preallocation} seconds=0.001')
                (root / 'run.log').write_text('\n'.join(log) + '\n')
                for phase in ('load', 'run'):
                    descriptors = [dict(role='data', flags=0x4000, bytes=4096)]
                    if wal_enabled:
                        descriptors.append(dict(role='wal', flags=0, bytes=4096))
                    (root / ('native-io-' + phase + '.json')).write_text(json.dumps(dict(
                        validation='PASS', mappings=[], descriptors=descriptors, wal_enabled=wal_enabled)))
                (root / 'memory-summary.json').write_text(json.dumps(dict(samples=2,
                    phase_sampled_peaks={'load': {}, 'run': {}},
                    whole_service_kernel_peak_bytes=max(16 * 1024**3, rss_limit + 1024**3),
                    configured_memory_max='max')))
                (root / 'run-time.log').write_text('User time (seconds): 100\nSystem time (seconds): 100\n'
                    f'Maximum resident set size (kbytes): {hwm_kib}\nMajor (requiring I/O) page faults: 0\n'
                    'Minor (reclaiming a frame) page faults: 10\n')
                result = check(root, verify_hashes=False)
                self.assertEqual(result['scope'], '200M_LOAD_20M_A_32_BYTE_DIAGNOSTIC_ONLY' if diagnostic else
                                 '200M_LOAD_20M_A_SCREEN_ONLY' if kind == 'screen' else
                                 '500M_LOAD_50M_A_TUNING_ONLY' if kind == 'tuning' else '5B_WORKLOAD')
                self.assertEqual(result['logical_pair_bytes'], diagnostic or 142)
                self.assertEqual(result['wal_enabled'], wal_enabled)
                self.assertEqual(result['memory_profile'], memory_profile)
                self.assertEqual(result['buffer_bytes'], buffer_bytes)
                self.assertEqual(result['workload_calls'], calls)
                self.assertIsNone(result['snapshot_seconds'])
                self.assertEqual(result['preallocate_bytes'], preallocation)
                if preallocation:
                    bad_summary = copy.deepcopy(summary)
                    bad_summary['storage']['database']['bytes'] += 4096
                    with self.assertRaisesRegex(ValueError, 'reservation exhausted'):
                        check(root, verify_hashes=False, summary_override=bad_summary)
                    good_log = (root / 'run.log').read_text()
                    for before, after in (('initial_bytes=20480', 'initial_bytes=0'),
                                          ('seconds=0.001', 'seconds=nan')):
                        (root / 'run.log').write_text(good_log.replace(before, after))
                        with self.assertRaisesRegex(ValueError, 'startup preallocation'):
                            check(root, verify_hashes=False)
                    (root / 'run.log').write_text(good_log)
                if diagnostic is not None:
                    bad_spec = dict(spec, kind='workload')
                    (root / 'spec.json').write_text(json.dumps(bad_spec))
                    with self.assertRaisesRegex(ValueError, 'cannot be a scored comparison'):
                        check(root, verify_hashes=False)
                    (root / 'spec.json').write_text(json.dumps(spec))
                    good_log = (root / 'run.log').read_text()
                    (root / 'run.log').write_text(good_log.replace('field_payload_bytes=10', 'field_payload_bytes=120'))
                    with self.assertRaisesRegex(ValueError, 'configuration mismatch'):
                        check(root, verify_hashes=False)
                    (root / 'run.log').write_text(good_log)
                if geometry is not None:
                    good_log = (root / 'run.log').read_text()
                    (root / 'run.log').write_text(good_log.replace('snapshot_support=false', 'snapshot_support=true'))
                    with self.assertRaisesRegex(ValueError, 'configuration mismatch'):
                        check(root, verify_hashes=False)
                    (root / 'run.log').write_text(good_log)
                if not wal_enabled:
                    good_log = (root / 'run.log').read_text()
                    (root / 'run.log').write_text(good_log.replace('wal=disabled', 'wal=enabled'))
                    with self.assertRaisesRegex(ValueError, 'configuration mismatch'):
                        check(root, verify_hashes=False)
                    (root / 'run.log').write_text(good_log)
                    io_file = root / 'native-io-load.json'
                    good_io = io_file.read_text()
                    bad_io = json.loads(good_io)
                    bad_io['descriptors'].append(dict(role='wal', flags=0, bytes=4096))
                    io_file.write_text(json.dumps(bad_io))
                    with self.assertRaisesRegex(ValueError, 'direct-I/O evidence'):
                        check(root, verify_hashes=False)
                    io_file.write_text(good_io)
                    bad_summary = copy.deepcopy(summary)
                    bad_summary['storage']['database.wal'] = {}
                    with self.assertRaisesRegex(ValueError, 'database files'):
                        check(root, verify_hashes=False, summary_override=bad_summary)
                if memory_profile != campaign.DEFAULT_MEMORY_PROFILE:
                    for change in ({'memory_profile': campaign.DEFAULT_MEMORY_PROFILE},
                                   {'buffer_bytes': 4294967296},
                                   {'rss_limit_bytes': campaign.RSS_LIMIT}):
                        (root / 'spec.json').write_text(json.dumps(dict(spec, **change)))
                        with self.subTest(change=change), self.assertRaises(ValueError):
                            check(root, verify_hashes=False)
                    (root / 'spec.json').write_text(json.dumps(spec))
                summary['steps'][0]['hwm_kib'] = (rss_limit // 1024) + 1
                (root / 'summary.json').write_text(json.dumps(summary))
                with self.assertRaisesRegex(ValueError, 'RSS exceeded'):
                    check(root, verify_hashes=False)


if __name__ == '__main__':
    unittest.main()
