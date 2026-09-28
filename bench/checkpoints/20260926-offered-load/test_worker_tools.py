#!/usr/bin/env python3
"""Worker sweep gates: only client-count plumbing changes; native mismatch fails."""
import copy
import json
import pathlib
import subprocess
import unittest

import worker_campaign as w
import validate_offered


class Gates(unittest.TestCase):
    def test_runners(self):
        for count in w.COUNTS:
            for profile, rates in w.c.GRIDS.items():
                root = pathlib.Path('/home/ubuntu/worker-dry-run.never')
                w.configure(root, profile, count)
                runners = {'axiom': w.c.inputs.axiom_runner(),
                           'rocks': w.c.inputs.rocks_runner(root),
                           'splinter': w.c.inputs.splinter_runner()}
                for engine, text in runners.items():
                    subprocess.run(['bash', '-n'], input=text, text=True, check=True)
                    self.assertIn(f'--clients {count} --schedule', text)
                    self.assertNotIn('--clients 96', text)
                    self.assertIn('-p loadthreadcount=16 ', text)
                    self.assertIn('-p offered.queue_capacity=65536', text)
                    self.assertIn('-p offered.rates=' + ','.join(map(str, rates)), text)
                    self.assertIn('flock -n 9', text)
                    self.assertIn('completed-results.sha256', text)
                    self.assertIn('permission_restore', text)
                    self.assertIn('sample_process_system_io.sh', text)
                    if engine == 'splinter':
                        self.assertIn(f'run_threads={count}; normal_bg=16', text)
                        self.assertIn('splinterdb.load_normal_bg=32', text)
                        self.assertIn('splinterdb.cache_mb=6144', text)
                        self.assertIn('permission_restore) == PASS', text)
                    else:
                        self.assertIn(f'-threads {count} ', text)
                        self.assertIn(f'-p runthreadcount={count} ', text)
                        self.assertNotIn('-threads 96 ', text)
                self.assertIn(f'threads={count}\\n', runners['axiom'])
                self.assertIn('axiom.memtable_pipeline_budget_bytes=637534208', runners['axiom'])
                self.assertIn('rocksdb.cache_size=65536', runners['rocks'])

    def test_native_splinter_counts(self):
        root = w.PREVIOUS
        metrics = json.loads((root / 'summary.json').read_text())
        original = (root / 'run.log').read_text()
        for count in (*w.COUNTS, 96):
            data = copy.deepcopy(metrics)
            data['config']['run_clients'] = count
            lines = original.splitlines()
            run_lines = [i for i, line in enumerate(lines)
                         if line.startswith('SplinterDB phase: ') and 'phase=run ' in line]
            self.assertEqual(len(run_lines), 1)
            i = run_lines[0]
            self.assertIn('clients=96 ', lines[i])
            lines[i] = lines[i].replace('clients=96 ', f'clients={count} ')
            validate_offered.native.check_native('\n'.join(lines), 'splinter', True, False, data)
            if count != 96:
                with self.assertRaisesRegex(ValueError, 'foreground clients'):
                    validate_offered.native.check_native(original, 'splinter', True, False, data)
            bad_load = copy.deepcopy(data)
            bad_load['config']['load_clients'] = 4
            with self.assertRaisesRegex(ValueError, 'full-scale load clients'):
                validate_offered.native.check_native('\n'.join(lines), 'splinter', True, False, bad_load)

    def test_existing_offered_baselines_still_validate(self):
        child = w.PRIOR_ROOT / 'm1.m1-hh85prv6/runs'
        for arm in w.c.ORDER:
            root = child / (arm + '-m1-hh85prv6')
            metrics = json.loads((root / 'summary.json').read_text())
            validate_offered.native.check_native((root / 'run.log').read_text(), arm.split('-')[0],
                                                  True, arm == 'axiom-on', metrics)

    def test_unique_identity_and_supported_counts(self):
        root = pathlib.Path('/home/ubuntu/worker-test.unique_tag')
        children = [w.child_path(root, n, p) for n in w.COUNTS for p in w.c.GRIDS]
        tags = [p.name.rsplit('.', 1)[1] for p in children]
        self.assertEqual(len(set(tags)), 6)
        self.assertEqual(tags[0], 'w16-c-unique-tag')
        with self.assertRaises(AssertionError):
            w.configure(root, 'C', 17)


if __name__ == '__main__':
    unittest.main()
