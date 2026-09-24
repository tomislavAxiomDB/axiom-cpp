#!/usr/bin/env python3
import csv
import json
import pathlib
import subprocess
import tempfile
import unittest

import static_campaign as campaign
import verify_cache_mode


class StaticTests(unittest.TestCase):
    def test_runner_guards_profiles_and_same_engine_contract(self):
        original = (campaign.INITIAL / 'runner.sh').read_text()
        candidate = campaign.runner_text(original)
        subprocess.run(['bash', '-n'], input=candidate, text=True, check=True)
        for required in ('fresh-pool-header', 'prior_service_ticks', 'prior_ycsb_ticks',
                         'predecessor-incomplete', 'predecessor.sha256', 'benchmark-lock',
                         'device-identity', 'device-mounted', 'device-has-holders',
                         'device-open', 'device-io-inflight', 'original-permissions',
                         'restore', 'verify_workspace.py', 'verify_fold_policy.py',
                         'axiom.page_cache_bytes=65536', 'axiom.disable_wal=true',
                         'axiom.trlmap_governor_fpr=0.025', 'axiom.memtable_bytes=11960320',
                         'axiom.memtable_pipeline_budget_bytes=637534208',
                         'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1',
                         'records == 5000000000 || $records == 10000000',
                         'sharing == true || $sharing == false',
                         '--records "$records"', '"${cache_validation[@]}"',
                         'verify_cache_mode.py" "$result" "$sharing"'):
            self.assertIn(required, candidate)
        self.assertEqual(candidate.count('blkdiscard --offset 0 --length "$capacity"'), 1)
        self.assertNotIn('axiom.page_cache_share_pipeline=true', candidate)

    def test_reject_changed_templates(self):
        with self.assertRaises(RuntimeError):
            campaign.runner_text('unrecognized runner')
        with self.assertRaises(RuntimeError):
            campaign.progress_text('unrecognized progress')

    def test_qualification_precedes_full_scale(self):
        self.assertEqual(list(campaign.ARMS), ['qualify-M1-on', 'qualify-M1-off',
                                               'M1-on', 'M1-off', 'E-off', 'F-off'])
        for name, arm in campaign.ARMS.items():
            self.assertEqual(arm['records'], 10000000 if name.startswith('qualify-') else 5000000000)
            self.assertEqual(arm['sharing'], name.endswith('-on'))
        self.assertEqual(campaign.ARMS['E-off']['operations'], 200000000)
        self.assertEqual(campaign.ARMS['F-off']['operations'], 1000000000)

    def test_mixed_progress_is_explicit_estimate(self):
        script = campaign.progress_text((campaign.INITIAL / 'progress.py').read_text())
        with tempfile.TemporaryDirectory(prefix='axiom-static-progress-') as name:
            root = pathlib.Path(name)
            (root / 'progress.py').write_text(script)
            (root / 'tracked-service.status').write_text('state=RUNNING\nworkload_letter=M1\n')
            (root / 'run.log').write_text('Run threads: 96\n'
                '2026-09-23 19:00:00 10 sec: 1100000 operations; [READ: Count=600000 Avg=1] '
                '[UPDATE: Count=300000 Avg=1] [INSERT: Count=100000 Avg=1] [SCAN: Count=100000 Avg=1]\n')
            report = json.loads(subprocess.check_output(['python3', '-B', str(root / 'progress.py')]))
            self.assertTrue(report['progress']['estimated_transactions'])
            self.assertEqual(report['progress']['operations'], 1000000)
            self.assertEqual(report['progress']['operation_calls'], 1100000)

    def test_off_mode_retains_memory_checks(self):
        pipeline = verify_cache_mode.qualified.PIPELINE
        with tempfile.TemporaryDirectory(prefix='axiom-static-cache-') as name:
            root = pathlib.Path(name)
            text = '[axiom-cache] phase=foreground floor_bytes=65536 slots=16 elastic_bytes=0 '
            text += 'elastic_peak_bytes=0 elastic_control_bytes=0 elastic_grows=0 elastic_shrinks=0\n'
            (root / 'run.log').write_text(text)
            row = dict(cache_pipeline_reserved_now=0, cache_pipeline_reserved_peak=0,
                memtable_reserved_now=pipeline, memtable_reservation_limit=pipeline,
                compaction_workspace_reserved_now=0, compaction_workspace_limit=0,
                resident_pipeline_limit=pipeline, cache_pipeline_reclaims=0, cache_pipeline_reclaim_ns=0)
            with (root / 'memory-samples.tsv').open('w') as stream:
                writer = csv.DictWriter(stream, fieldnames=list(row), delimiter='\t')
                writer.writeheader()
                writer.writerows([row, row, dict(row, memtable_reserved_now=0)])
            self.assertEqual(verify_cache_mode.verify(root, False)['validation'], 'PASS')
            for old, new in (('floor_bytes=65536', 'floor_bytes=0'),
                             ('elastic_bytes=0', 'elastic_bytes=1060864'),
                             ('elastic_control_bytes=0', 'elastic_control_bytes=9336')):
                (root / 'run.log').write_text(text.replace(old, new))
                with self.assertRaises(ValueError):
                    verify_cache_mode.verify(root, False)


if __name__ == '__main__':
    unittest.main()
