#!/usr/bin/env python3
import pathlib
import re
import subprocess
import types
import unittest
from unittest import mock

import competitor_profiles
try:
    import validate_ycsb_5b as common
except ModuleNotFoundError:
    import validate as common

BASE = pathlib.Path('/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8')


class CompetitorProfileTests(unittest.TestCase):
    def validator(self):
        source = competitor_profiles.splinter_validator((BASE / 'validate.py').read_text())
        module = types.ModuleType('derived_splinter_validator')
        with mock.patch.dict('sys.modules', validate_ycsb_5b=common):
            exec(compile(source, '<derived-splinter-validator>', 'exec'), module.__dict__)
        return module

    def test_existing_qualification_still_validates(self):
        gate = self.validator()
        log = (BASE / 'qualification/run.log').read_text()
        result = gate.check_log(log.splitlines(), 'A', records=1000000, operations=100000,
            database='/mnt/nvme1/splinter-wal-off-A-gate.5raxdg7y/database', wal_enabled=False)
        self.assertEqual(result['validation'], 'PASS')
        self.assertIsNone(result['mixed_logical_counts'])

    def mixed_fixture(self):
        log = (BASE / 'qualification/run.log').read_text()
        replacement = ('2026-09-22 02:24:03 0 sec: 110000 operations; '
            '[READ: Count=60000 Avg=1] [UPDATE: Count=30000 Avg=1] '
            '[INSERT: Count=10000 Avg=1] [SCAN: Count=10000 Avg=1]')
        log, n = re.subn(r'^.*100000 operations;.*$', replacement, log, flags=re.M)
        self.assertEqual(n, 1)
        return log

    def test_mixed_counts_and_profile_failures(self):
        gate = self.validator()
        log = self.mixed_fixture()
        args = dict(letter='M1', records=1000000, operations=100000,
            database='/mnt/nvme1/splinter-wal-off-A-gate.5raxdg7y/database', wal_enabled=False)
        result = gate.check_log(log.splitlines(), **args)
        self.assertEqual(result['mixed_logical_counts']['READMODIFYWRITE'], 10000)
        self.assertEqual(sum(result['mixed_logical_counts'].values()), 100000)
        for old, new in (('use_log=0', 'use_log=1'), ('io_flags=16450', 'io_flags=2'),
                         ('thread_capacity=128', 'thread_capacity=64'),
                         ('READ: Count=60000', 'READ: Count=70000'),
                         ('Run cleanup(sec):', 'Missing cleanup(sec):')):
            with self.assertRaises(ValueError):
                gate.check_log(log.replace(old, new).splitlines(), **args)
        with self.assertRaises(ValueError):
            gate.check_log((log + '\n[SCAN_FAILED: Count=1 Avg=0]').splitlines(), **args)

    def test_runner_retains_guards_and_configuration(self):
        runner = competitor_profiles.splinter_runner((BASE / 'runner.sh').read_text())
        subprocess.run(['bash', '-n'], input=runner, text=True, check=True)
        for token in ('device-identity', 'device-mounted', 'device-open', 'device-holders',
                      'benchmark-lock', 'prior_service_ticks', 'prior_ycsb_ticks',
                      'predecessor.sha256', 'original-permissions', 'engine-hashes',
                      'qualification/fresh-results.sha256', 'splinterdb.cache_mb=6144',
                      'splinterdb.direct=true', 'splinterdb.use_log=false',
                      'loadthreadcount=20', 'recordcount=$records',
                      'records == 5000000000 || $records == 10000000',
                      'operations=20000000', '--qualification-records 10000000',
                      'updates=0.2; inserts=0.1; scans=0.1; rmw=0.1'):
            self.assertIn(token, runner)
        self.assertEqual(runner.count('blkdiscard --offset 0 --length "$discard_bytes"'), 1)

    def test_unknown_templates_are_rejected(self):
        for derive in (competitor_profiles.splinter_runner, competitor_profiles.splinter_validator):
            with self.assertRaises(RuntimeError):
                derive('unrecognized input')

    def test_rocks_mixed_profile_preserves_native_configuration(self):
        base = pathlib.Path('/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2/runs/rocks-A.Y8E3XO74')
        runner = competitor_profiles.rocks_runner((base / 'runner.sh').read_text(),
                                                  pathlib.Path('/home/ubuntu/axiom-eval-rocks-test'))
        subprocess.run(['bash', '-n'], input=runner, text=True, check=True)
        for token in ('benchmark-lock-busy', 'check_idle', 'check_fs', 'wrong-filesystem',
                      'unexpected-online-discard', 'filesystem-space-below-1.5TiB',
                      'rocksdb.preset=meta_direct_microcache', 'rocksdb.cache_size=65536',
                      'rocksdb.block_size=4096', 'rocksdb.max_open_files=-1',
                      'rocksdb.disable_wal=true', 'rocksdb.wait_for_compact_on_cleanup=true',
                      'loadthreadcount=16', 'runthreadcount=96', 'recordcount=$records',
                      '--records "$records"', 'qualification/results.sha256',
                      'progress.py stop_tracked_ycsb_run.sh ycsb launch.env)',
                      'p_update=0.2; p_insert=0.1; p_scan=0.1; p_rmw=0.1',
                      'rocks-metadata.tar.zst'):
            self.assertIn(token, runner)
        self.assertNotIn('recordcount=5000000000', runner)
        self.assertNotIn('records=5000000000\\noperations=', runner)
        with self.assertRaises(RuntimeError):
            competitor_profiles.rocks_runner('unrecognized', base)


if __name__ == '__main__':
    unittest.main()
