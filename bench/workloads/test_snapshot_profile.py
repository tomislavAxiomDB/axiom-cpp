#!/usr/bin/env python3
"""Reject the original configuration mistakes before any database access."""
import argparse
import copy
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from snapshot_profile import PROFILE, PROFILE_NAME, check_config, check_service, environment, preflight
from run_snapshot_cases import REPRESENTATIVE, command_for

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True, type=Path)
args, rest = parser.parse_known_args()
BINARY = args.binary.resolve()
ENGINE = 'rocksdb' if BINARY.name.startswith('rocksdb-') else 'axiom'


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='snapshot-profile-check.', dir='/mnt/nvme1')
        self.root = Path(self.temporary.name)
        self.command = command_for(BINARY, self.root, REPRESENTATIVE, True)
        self.env = environment(ENGINE)

    def tearDown(self):
        self.temporary.cleanup()

    def rejected_native(self, command, env=None):
        result = subprocess.run(command, env=self.env if env is None else env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / 'db').exists())
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([row['event'] for row in rows], ['failure'])
        return rows[0]['message']

    def test_native_production_preflight_has_no_database_side_effects(self):
        actual = preflight(self.command, ENGINE, self.env)
        self.assertEqual(actual['engine_config'], PROFILE['engines'][ENGINE])
        self.assertFalse((self.root / 'db').exists())

    def test_reopen_preflight_preserves_profile_without_database_access(self):
        actual = preflight([*self.command, '--reopen-only', '1'], ENGINE, self.env)
        self.assertEqual(actual['driver'], 'snapshot-reopen-v1')
        self.assertEqual(actual['engine_config'], PROFILE['engines'][ENGINE])
        self.assertFalse((self.root / 'db').exists())

    def test_reopen_refuses_missing_fixture_without_creating_it(self):
        case = ('missing', 257, 127, 2, 0, 16, 1, 0, 4, 0)
        command = [*command_for(BINARY, self.root, case, False), '--reopen-only', '1']
        result = subprocess.run(command, env=self.env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / 'db').exists())
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual(rows[-1]['event'], 'failure')
        self.assertIn('existing workload database directory', rows[-1]['message'])

    def test_single_reader_and_short_production_phases_are_rejected(self):
        for option, value in (('--readers', '1'), ('--read-seconds', '0')):
            command = self.command.copy()
            command[command.index(option) + 1] = value
            self.assertIn('production throughput requires', self.rejected_native(command))

    def test_reopen_refuses_an_empty_existing_directory(self):
        case = ('empty-directory', 257, 127, 2, 0, 16, 1, 0, 4, 0)
        (self.root / 'db').mkdir()
        command = [*command_for(BINARY, self.root, case, False), '--reopen-only', '1']
        result = subprocess.run(command, env=self.env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertNotEqual(result.returncode, 0)
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual(rows[-1]['event'], 'failure')
        self.assertFalse((self.root / 'db/layout.meta').exists())
        self.assertFalse((self.root / 'db/CURRENT').exists())
        if ENGINE == 'axiom':
            self.assertEqual(list((self.root / 'db').iterdir()), [])
            self.assertIn('existing workload database metadata', rows[-1]['message'])

    def test_previous_wrong_settings_are_rejected_before_open(self):
        wrong = ({'flush_threads': 2, 'flush_sort_threads': 2, 'compaction_threads': 2,
                  'merge_partitions': 4, 'routing_fpr_target': .01, 'routing_initial_bits': 16,
                  'storage_backend': 'directory', 'storage_path': '', 'memtable_shards': 16,
                  'adaptive_memtable_shards': False, 'write_buffer_bytes': 19922944,
                  'allocator': 'jemalloc', 'align_small_records': False,
                  'cache_bytes': 0, 'cache_share_pipeline': False}
                 if ENGINE == 'axiom' else
                 {'flush_threads': 2, 'compaction_threads': 2, 'cache_bytes': 0,
                  'write_buffer_bytes': 19922944, 'max_write_buffers': 32,
                  'write_buffer_manager': True, 'block_align': False})
        actual = preflight(self.command, ENGINE, self.env)
        for key, value in wrong.items():
            with self.subTest(key=key):
                drift = copy.deepcopy(actual)
                drift[key] = drift['engine_config'][key] = value
                with self.assertRaisesRegex(RuntimeError, 'configuration drift'):
                    check_config(drift, ENGINE)
                # Exercise the real executable's guard with a mismatching lock,
                # without --check-config. The database must still not be opened.
                lock = copy.deepcopy(PROFILE)
                lock['engines'][ENGINE][key] = value
                path = self.root / 'wrong-profile.json'
                path.write_text(json.dumps(lock))
                command = self.command.copy()
                command[command.index('--profile-lock') + 1] = str(path)
                self.assertIn('effective engine configuration differs', self.rejected_native(command))

    def test_fixture_cannot_be_used_at_one_billion(self):
        command = command_for(BINARY, self.root, REPRESENTATIVE, False)
        self.assertIn('fixture configuration cannot', self.rejected_native(command))

    def test_explicit_profile_and_lock_are_required(self):
        command = self.command.copy()
        index = command.index('--profile')
        del command[index:index + 2]
        self.assertIn('explicit configuration profile', self.rejected_native(command))
        command = self.command.copy()
        index = command.index('--profile-lock')
        del command[index:index + 2]
        self.assertIn('configuration lock', self.rejected_native(command))

    def test_environment_override_is_rejected_before_open(self):
        env = {**self.env, 'AXIOM_ROUTE_STREAMING': '0'}
        self.assertIn('effective environment differs', self.rejected_native(self.command, env))
        with patch.dict(os.environ, {'AXIOM_ROUTE_STREAMING': '0'}):
            with self.assertRaisesRegex(RuntimeError, 'unapproved environment override'):
                environment(ENGINE)

    def test_unapproved_process_memory_cap_is_rejected(self):
        def unlimited(command, **_):
            return PROFILE['service'][command[-2]] + '\n'
        with patch('snapshot_profile.subprocess.check_output', side_effect=unlimited):
            check_service('test.service')
        def capped(command, **_):
            return str(8 << 30) + '\n' if 'MemoryMax' in command else unlimited(command)
        with patch('snapshot_profile.subprocess.check_output', side_effect=capped):
            with self.assertRaisesRegex(RuntimeError, 'unapproved service MemoryMax'):
                check_service('test.service')


if __name__ == '__main__':
    unittest.main(argv=[__file__, *rest])
