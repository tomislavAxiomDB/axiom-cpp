import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


SPEC = importlib.util.spec_from_file_location('scale_protocol', Path(__file__).parents[1] / 'production_scale_protocol.py')
protocol = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(protocol)


class GrowthProtocolTest(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.TemporaryDirectory()
        self.addCleanup(self.root.cleanup)
        self.path = Path(self.root.name) / 'growth.jsonl'
        self.config = dict(event='growth_config', records_before=1_000_000_000,
                           insert_count=4_000_000_000, clients=96)
        self.complete = dict(event='growth_complete', valid=True, completed=4_000_000_000,
                             elapsed_us=3_000_000, cleanup_us=200, records_after=5_000_000_000)

    def write(self, *rows):
        self.path.write_text(''.join(json.dumps(row) + '\n' for row in rows))

    def reader(self):
        return protocol.GrowthProgress(1_000_000_000, 4_000_000_000, 96)

    def test_large_count_and_live_partial_tail(self):
        self.write(self.config)
        tail = json.dumps(self.complete) + '\n'
        with self.path.open('a') as out:
            out.write(tail[:18])
        reader = self.reader()
        self.assertEqual(reader.read(self.path)['operations'], 0)
        with self.path.open('a') as out:
            out.write(tail[18:])
        self.assertEqual(reader.read(self.path, final=True)['operations'], 4_000_000_000)
        self.assertEqual(reader.complete['records_after'], 5_000_000_000)

    def test_reject_missing_or_partial_completion(self):
        for text in ['', json.dumps(self.config) + '\n', json.dumps(self.config) + '\n' + json.dumps(self.complete)]:
            with self.subTest(text=text):
                self.path.write_text(text)
                with self.assertRaises(RuntimeError):
                    self.reader().read(self.path, final=True)

    def test_reject_failed_or_mismatched_completion(self):
        for change in [dict(valid=False), dict(valid=1), dict(completed=3_999_999_999),
                       dict(records_after=1_000_000_000), dict(cleanup_us=-1), dict(elapsed_us=True)]:
            with self.subTest(change=change):
                self.write(self.config, dict(self.complete, **change))
                with self.assertRaises(RuntimeError):
                    self.reader().read(self.path, final=True)

    def test_reject_wrong_config_and_out_of_order_records(self):
        sample = dict(event='growth_sample', completed=10, elapsed_us=100)
        cases = [(dict(self.config, clients=95), self.complete),
                 (dict(self.config, records_before=0), self.complete),
                 (dict(self.config, insert_count=3), self.complete),
                 (self.config, self.config), (sample,),
                 (self.config, sample, dict(sample, completed=9)),
                 (self.config, sample, dict(sample, elapsed_us=99)),
                 (self.config, self.complete, sample)]
        for rows in cases:
            with self.subTest(rows=rows):
                self.write(*rows)
                with self.assertRaises(RuntimeError):
                    self.reader().read(self.path, final=True)

    def test_stage_preserves_profile_and_uses_separate_growth_mode(self):
        settings = {'recordcount': '1000000000', 'operationcount': '1000000000',
                    'loadthreadcount': '16', 'runthreadcount': '96',
                    'axiom.storage_backend': 'raw', 'axiom.storage_path': '/dev/nvme2n1',
                    'axiom.memtable_pipeline_budget_bytes': '637534208',
                    'axiom.trl_governor_fpr': '0.05', 'phase.schedule': 'A:86400000'}
        base = ['/native/ycsb', '-db', 'axiom', '-threads', '96', '-P', '/native/workload', '-load', '-run']
        for k, v in settings.items():
            base += ['-p', k + '=' + v]
        for mode in [dict(inserts=4_000_000_000), dict(seconds=10800),
                     dict(seconds=10800, profile='M0'), dict(verify=True)]:
            args = protocol.stage_args(base, 1_000_000_000, 'stage', Path(self.root.name), **mode)
            props = protocol.properties(args)
            for key in settings:
                if key.startswith('axiom.') or key.endswith('threadcount'):
                    self.assertEqual(props[key], settings[key])
            self.assertNotIn('-load', args)
            self.assertEqual(args.count('-run'), 1)
            if 'inserts' in mode:
                self.assertEqual(props['growth.records'], '4000000000')
                self.assertEqual(props['operationcount'], '0')
                self.assertEqual(props['insertproportion'], '1')
                self.assertFalse(any(k.startswith('phase.') for k in props))
            else:
                self.assertFalse(any(k.startswith('growth.') for k in props))
            if mode.get('profile') == 'M0':
                self.assertEqual(props['phase.schedule'], 'M0:10800000')
                self.assertEqual(props['phase.insert_budget'], '0')
                self.assertEqual(props['insertproportion'], '0')
                self.assertEqual(props['scanproportion'], '0.1')
                self.assertEqual(props['readmodifywriteproportion'], '0.1')
                self.assertEqual(props['updateproportion'], '0.3')

    def test_mixed_progress_counts_rmw_once_and_refuses_failures(self):
        row = dict(elapsed_us=1000000, slots=[{}, dict(
            calls={'READ': {'count': 60}, 'UPDATE': {'count': 40}, 'SCAN': {'count': 10}},
            logical={'READ': {'count': 50}, 'UPDATE': {'count': 30},
                     'SCAN': {'count': 10}, 'READMODIFYWRITE': {'count': 10}})])
        progress = protocol.timed_progress(row)
        self.assertEqual(progress['operations'], 100)
        self.assertEqual(progress['engine_calls'], 110)
        self.assertEqual(progress['ops_per_second'], 100)
        for population in ('calls', 'logical'):
            row['slots'][1][population]['READ-FAILED'] = {'count': 1}
            with self.assertRaises(RuntimeError):
                protocol.timed_progress(row)
            del row['slots'][1][population]['READ-FAILED']

    def test_reject_ambiguous_or_overflowing_stage(self):
        for args, records, mode in [(['/ycsb', '-p', 'x=1', '-p', 'x=2'], 10, dict(inserts=1)),
                                    (['/ycsb'], 2**64 - 1, dict(inserts=1)),
                                    (['/ycsb'], 10, dict(inserts=1, seconds=5))]:
            with self.assertRaises(RuntimeError):
                protocol.stage_args(args, records, 'test', Path(self.root.name), **mode)

    def test_campaign_order_capacity_and_failure(self):
        for fits, fail in [(True, False), (False, False), (True, True)]:
            calls, decisions = [], []
            def stage(records, label, **mode):
                calls.append((records, label, mode))
                if label == 'grow-5b' and fail:
                    raise RuntimeError('native growth incomplete')
                return {'storage': dict(allocated_bytes=100 if fits else 600,
                                        peak_allocated_bytes=120 if fits else 700, usable_bytes=1000)}
            if fail:
                with self.assertRaisesRegex(RuntimeError, 'incomplete'):
                    protocol.run_campaign(stage, decisions.append, lambda: 50000)
                self.assertEqual(calls[-1][1], 'grow-5b')
                self.assertEqual(decisions, [])
                continue
            records = protocol.run_campaign(stage, decisions.append, lambda: 50000)
            expected = ['handoff-verify', 'a-1b', 'grow-5b']
            expected += ['a-5b', 'grow-10b'] if fits else []
            expected += ['a-final-10b' if fits else 'a-final-5b', 'final-reopen']
            self.assertEqual([c[1] for c in calls], expected)
            self.assertEqual(records, 10_000_000_000 if fits else 5_000_000_000)
            self.assertEqual(decisions[0]['fits_conservative_compaction_bound'], fits)

    def test_no_stage_starts_after_budget_expired(self):
        calls = []
        with self.assertRaisesRegex(RuntimeError, 'time remaining'):
            protocol.run_campaign(lambda *a, **k: calls.append(a), lambda _: None, lambda: 0)
        self.assertEqual(calls, [])


if __name__ == '__main__':
    unittest.main()
