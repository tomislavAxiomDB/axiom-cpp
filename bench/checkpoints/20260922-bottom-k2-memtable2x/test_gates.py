#!/usr/bin/env python3
"""Small read-only exact-config gate for the corrected 2x/2x request."""
import importlib.util
import pathlib
import unittest

BENCH = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('campaign_gates', BENCH / 'validate_ycsb_5b.py')
gates = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gates)


class TwoTimes(unittest.TestCase):
    def test_exact_2x_2x_rolling_wal_off(self):
        text = gates.Gates().fixture('axiom', 'A')
        text = '\n'.join(line for line in text.splitlines()
                         if not line.startswith('[axiom-wal-write-pipeline]'))
        text = text.replace('wal=enabled', 'wal=disabled').replace(
            '[axiom-wal-sync] errors=0',
            '[axiom-wal-sync] requests=0 completions=0 busy_skips=0 errors=0 busy=0')
        text = text.replace('AXIOM_CONFIG ', 'AXIOM_CONFIG rolling_bottom=1 ').replace(
            'memtable_pipeline_budget_bytes=637534208',
            'memtable_pipeline_budget_bytes=1275068416 memtable_bytes_per_shard=23920640')
        expected = dict(wal_enabled=False, rolling_bottom=True,
            memtable_bytes_per_shard=23920640, memtable_pipeline_budget_bytes=1275068416)
        def validate(candidate):
            return gates.check_log(candidate.splitlines(), 'axiom', 'A',
                                   5000000000, 1000000000, **expected)
        self.assertEqual(validate(text)['validation'], 'PASS')
        for old, new in (('23920640', '95682560'), ('1275068416', '5100273664'),
                         ('23920640', '47841280'), ('1275068416', '2550136832'),
                         ('23920640', '11960320'), ('1275068416', '637534208'),
                         ('rolling_bottom=1', 'rolling_bottom=0'),
                         ('memtable_bytes_per_shard=23920640', ''),
                         ('wal=disabled', 'wal=enabled'), ('slots=16', 'slots=32')):
            with self.subTest(old=old, new=new), self.assertRaises(ValueError):
                validate(text.replace(old, new))


if __name__ == '__main__':
    unittest.main()

