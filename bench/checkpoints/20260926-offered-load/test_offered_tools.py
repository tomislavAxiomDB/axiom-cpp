#!/usr/bin/env python3
"""Offline runner, malformed-result, late-completion and replay/report gates."""
import copy
import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock
import offered_campaign as campaign
import offered_progress
import report_offered
import validate_offered as validate

FIXTURE = pathlib.Path('/home/ubuntu/axiom-offered-demandwake.20260926.BsQdE1MM')


class Gates(unittest.TestCase):
    def check(self, events=None):
        if events is None:
            return validate.check_metrics(FIXTURE / 'mixed.jsonl', 1000, 'C:100,M1:100,C:100', 4, [10000]*3)
        with mock.patch.object(validate.native, 'records', return_value=events):
            return self.check()

    def test_valid_and_late(self):
        result = self.check()
        self.assertEqual(sum(p['offered'] for p in result['phases']), 3000)
        late = validate.check_metrics(FIXTURE / 'held.jsonl', 1000, 'C:40,C:40', 1, [1000]*2)
        self.assertEqual(sum(p['rejected'] for p in late['phases']), 75)
        self.assertGreater(late['phases'][0]['tail_us'], 50000)

    def test_reject_corrupt_results(self):
        original = validate.native.records(FIXTURE / 'mixed.jsonl')
        changes = [
            lambda e: e['offered_complete'][0].update(valid=False),
            lambda e: e['offered_complete'][0].update(generated=1),
            lambda e: e['offered_final'][0].update(queue_size=1),
            lambda e: e['offered_final'][0]['slots'][0]['ops']['READ'].update(rejected=1),
            lambda e: e['offered_final'][0]['slots'][0]['ops']['READ']['response'].update(histogram_count=0),
            lambda e: e['run_final'][0]['slots'][1].update(read_value_bytes=1),
            lambda e: e['offered_config'][0]['schedule'][0].update(rate=1),
        ]
        for change in changes:
            events = copy.deepcopy(original); change(events)
            with self.assertRaises(ValueError):
                self.check(events)

    def test_generator_lag_flag_not_silent_pass(self):
        events = validate.native.records(FIXTURE / 'mixed.jsonl')
        c = events['offered_final'][0]['slots'][0]['ops']['READ']['producer_lag']
        c.update(p99_us=1000, p999_us=1000)
        self.assertFalse(self.check(events)['phases'][0]['generator_qualified'])

    def test_runner_profiles(self):
        for profile, rates in campaign.GRIDS.items():
            root = pathlib.Path('/home/ubuntu/never-launched-offered-test')
            campaign.configure(root, profile)
            runners = {'axiom': campaign.inputs.axiom_runner(), 'rocks': campaign.inputs.rocks_runner(root),
                       'splinter': campaign.inputs.splinter_runner()}
            for engine, text in runners.items():
                subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                self.assertIn('-p offered.rates=' + ','.join(map(str, rates)), text)
                self.assertIn('-p offered.key_domain=initial', text)
                self.assertIn('phase.schedule=' + ','.join(profile + ':180000' for _ in rates), text)
                self.assertIn('validate_offered.py', text)
                self.assertIn('flock -n 9', text)
                self.assertIn('loadthreadcount=16', text)
                self.assertIn('sample_process_system_io.sh', text)
                self.assertNotIn('python3 "$result/validate_phases.py"', text)
                self.assertNotIn('python3 validate_phases.py', text)
            self.assertIn('permission_restore) == PASS', runners['splinter'])
            self.assertIn('OFFERED_RUN_STARTED', runners['rocks'])

    def test_profile_identity_convention(self):
        root = pathlib.Path('/home/ubuntu/axiom-offered-curves.20260926.unique_tag')
        children = [campaign.profile_root(root, p) for p in campaign.GRIDS]
        tags = [p.name.rsplit('.', 1)[1].replace('_', '-') for p in children]
        self.assertEqual(len(set(tags)), len(children))
        self.assertEqual(tags, ['c-unique-tag', 'm1-unique-tag'])

    def test_progress_and_report(self):
        data = self.check(); data['validation'] = 'PASS'
        with tempfile.TemporaryDirectory(prefix='offered-tools-test.') as directory:
            root = pathlib.Path(directory)
            (root / 'phases.jsonl').write_text((FIXTURE / 'mixed.jsonl').read_text())
            (root / 'summary.json').write_text(json.dumps(data))
            progress = offered_progress.progress(root)
            self.assertEqual(progress['completed'], 3000)
            self.assertEqual(progress['rejected'], 0)
            report = report_offered.report(root, 'fake')
            self.assertEqual(report['complete']['generated'], 3000)
            intervals = [json.loads(s) for s in (root / 'offered-intervals.jsonl').read_text().splitlines()]
            self.assertEqual(sum(s['completed'] for s in intervals), 3000)


if __name__ == '__main__':
    unittest.main()
