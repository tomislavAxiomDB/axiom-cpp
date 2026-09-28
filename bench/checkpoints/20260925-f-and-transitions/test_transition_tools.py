#!/usr/bin/env python3
"""Offline launch-template and interval-accounting gates; no engine execution."""
import copy
import json
import pathlib
import subprocess
import tempfile
import unittest
import report_phases
import transition_inputs
import transition_campaign


class Gates(unittest.TestCase):
    def test_runner_profiles(self):
        runners = {'axiom': transition_inputs.axiom_runner(),
                   'rocks': transition_inputs.rocks_runner(pathlib.Path('/home/ubuntu/test-only-never-launched')),
                   'splinter': transition_inputs.splinter_runner()}
        for engine, text in runners.items():
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            self.assertIn('phase.schedule=' + transition_inputs.SCHEDULE, text)
            self.assertIn('phase.insert_budget=1000000000', text)
            self.assertIn('phase.seed=20260925', text)
            self.assertIn('loadthreadcount=16', text)
            self.assertIn('validate_phases.py', text)
            self.assertIn('phases.jsonl', text)
            self.assertIn('flock -n 9', text)
            self.assertIn('sample_process_system_io.sh', text)
        self.assertIn('--sharing', runners['axiom'])
        self.assertIn('normal_bg=16', runners['splinter'])
        self.assertIn('qualification.sha256', runners['splinter'])
        self.assertIn('check_phase_predecessor.py', runners['rocks'])
        self.assertNotIn('if [[ ${1:-} == --launch ]]', runners['rocks'])
        env = transition_campaign.splinter_launch_environment(
            {'binaries': {'libsplinterdb.so': 'qualified-library'}},
            runners['splinter'], 1211180777472)
        self.assertEqual(env['discard_bytes'], '1211180777472')

    def test_unique_anchors(self):
        for text in ('', 'xx'):
            with self.assertRaises(ValueError):
                transition_inputs.replace_once(text, 'x', 'y')

    def test_interval_percentile_bounds(self):
        self.assertIsNone(report_phases.coarse_percentile({}, .99))
        self.assertEqual(report_phases.coarse_percentile({1: 100}, .99), {'lower_us': 0, 'upper_us': 1})
        self.assertEqual(report_phases.coarse_percentile({1: 98, 4: 2}, .99), {'lower_us': 7, 'upper_us': 15})
        with tempfile.TemporaryDirectory(prefix='phase-tools-test.') as directory:
            root = pathlib.Path(directory)
            one = dict(event='run_sample', elapsed_us=1000000,
                       slots=[dict(slot=0), dict(slot=1, logical={
                           'READ': dict(count=100, latency_ns=100000, latency_log2_us={'1': 100})})])
            two = copy.deepcopy(one)
            two.update(event='run_final', elapsed_us=2000000)
            two['slots'][1]['logical']['READ'] = dict(count=102, latency_ns=124000,
                                                      latency_log2_us={'1': 100, '4': 2})
            (root / 'phases.jsonl').write_text(json.dumps(one) + '\n' + json.dumps(two) + '\n')
            self.assertEqual(report_phases.intervals(root, {'config': {'schedule': [{'slot': 1, 'name': 'C'}]}}), 2)
            last = json.loads((root / 'intervals.jsonl').read_text().splitlines()[-1])
            self.assertEqual(last['completions'], 2)
            self.assertEqual(last['mean_us'], 12)
            self.assertEqual(last['live_counter_skew'], 0)
            self.assertEqual(last['p99_coarse_us'], {'lower_us': 7, 'upper_us': 15})


if __name__ == '__main__':
    unittest.main()
