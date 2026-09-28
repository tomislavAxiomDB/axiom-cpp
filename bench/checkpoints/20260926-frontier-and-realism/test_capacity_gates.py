#!/usr/bin/env python3
"""Mutation tests, not new performance evidence, against completed native logs."""
import json
import pathlib
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / '20260925-f-and-transitions'))
sys.path.insert(0, str(HERE.parent / '20260923-shared-pipeline-cache'))
sys.path.insert(0, str(HERE.parent / '20260923-comprehensive-evaluation'))
import validate_phases as native
import verify_cache_mode
import rocks_cache_config

PRIOR = pathlib.Path('/home/ubuntu/axiom-offered-curves.20260926.hh85prv6/m1.m1-hh85prv6/runs')


def fixture(arm):
    root = PRIOR / (arm + '-m1-hh85prv6')
    return (root / 'run.log').read_text(), json.loads((root / 'summary.json').read_text())


class CapacityGates(unittest.TestCase):
    def test_exact_future_adapter_overlay(self):
        path = pathlib.Path('/home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build/source/rocksdb/rocksdb_db.cc')
        source = path.read_text()
        result = rocks_cache_config.transform(source)
        self.assertIn('capacity, shard_bits, false, 0.5', result)
        self.assertIn('props.GetProperty("rocksdb.cache_shard_bits", "0")', result)
        self.assertLess(result.index('(void)MicrocacheShardBits(props);'), result.index('  ref_cnt_++;'))
        self.assertIn('const auto status = db_iter->status();', result)
        self.assertIn('rocksdb::kFullChargeCacheMetadata', result)
        with self.assertRaisesRegex(ValueError, 'hash mismatch'):
            rocks_cache_config.transform(source + '\n')

    def test_axiom_explicit_floor(self):
        original, metrics = fixture('axiom-on')
        for capacity in (4 * 2**30, 8 * 2**30):
            old = '[config] page_cache_bytes=65536 slots=16'
            self.assertEqual(original.count(old), 1)
            text = original.replace(old, f'[config] page_cache_bytes={capacity} slots={capacity // 4096}')
            native.check_native(text, 'axiom', True, True, metrics, cache_bytes=capacity)
            with self.assertRaisesRegex(ValueError, 'obligatory cache floor'):
                native.check_native(text, 'axiom', True, True, metrics)
            with self.assertRaisesRegex(ValueError, 'obligatory cache floor'):
                native.check_native(original, 'axiom', True, True, metrics, cache_bytes=capacity)

    def test_rocks_capacity_sharding_and_accounting(self):
        original, metrics = fixture('rocks')
        for capacity in (2 * 2**30, 6 * 2**30):
            text = original.replace('ROCKS_MICROCACHE capacity_bytes=65536 num_shard_bits=0 shards=1 ',
                                    f'ROCKS_MICROCACHE capacity_bytes={capacity} num_shard_bits=6 shards=64 ')
            self.assertNotEqual(text, original)
            native.check_native(text, 'rocks', True, False, metrics, cache_bytes=capacity, cache_shard_bits=6)
            for bad in (text.replace('num_shard_bits=6', 'num_shard_bits=0'),
                        text.replace('shards=64', 'shards=1'),
                        text.replace('cache_entry_metadata_charge=full', 'cache_entry_metadata_charge=none'),
                        text.replace('direct_reads=1', 'direct_reads=0')):
                with self.assertRaises(ValueError):
                    native.check_native(bad, 'rocks', True, False, metrics,
                                        cache_bytes=capacity, cache_shard_bits=6)
            with self.assertRaises(ValueError):
                native.check_native(text, 'rocks', True, False, metrics)
        for bad in (True, -1, 20, '6'):
            with self.assertRaisesRegex(ValueError, 'shard bits'):
                native.check_native(original, 'rocks', True, False, metrics, cache_shard_bits=bad)

    def test_splinter_both_lifecycle_capacities(self):
        original, metrics = fixture('splinter')
        for capacity in (10 * 2**30, 14 * 2**30):
            text = original.replace('cache_bytes=6442450944', f'cache_bytes={capacity}')
            native.check_native(text, 'splinter', True, False, metrics, cache_bytes=capacity)
            with self.assertRaisesRegex(ValueError, 'cache capacity'):
                native.check_native(text.replace(f'cache_bytes={capacity}', 'cache_bytes=6442450944', 1),
                                    'splinter', True, False, metrics, cache_bytes=capacity)
            with self.assertRaises(ValueError):
                native.check_native(text, 'splinter', True, False, metrics)

    def test_existing_on_accounting_unchanged(self):
        root = PRIOR / 'axiom-on-m1-hh85prv6'
        result = verify_cache_mode.verify(root, True)
        self.assertEqual(result['obligatory_floor_bytes'], 65536)
        self.assertEqual(result['pipeline_limit_bytes'], 637534208)
        with self.assertRaisesRegex(ValueError, 'explicit sharing configuration'):
            verify_cache_mode.verify(root, True, floor_bytes=4 * 2**30)


if __name__ == '__main__':
    unittest.main()
