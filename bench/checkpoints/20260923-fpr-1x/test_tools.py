#!/usr/bin/env python3
import subprocess
import types
import unittest

from prepare import MEMTABLE, PIPELINE, TARGETS, runner_text, validator_text, workspace_text


def module(text):
    result = types.ModuleType('fpr_test_module')
    exec(compile(text, '<generated-validator>', 'exec'), result.__dict__)
    return result


class Checks(unittest.TestCase):
    def test_both_requested_configurations_and_guards(self):
        self.assertEqual(MEMTABLE, 11960320)
        self.assertEqual(PIPELINE, 637534208)
        self.assertEqual(TARGETS, {'half': '0.025', 'quarter': '0.0125'})
        for arm, target in TARGETS.items():
            text = runner_text(arm)
            subprocess.run(['bash', '-n'], input=text, text=True, check=True)
            for token in ('recordcount=5000000000', 'operations=1000000000',
                          'loadthreadcount=16', 'runthreadcount=96',
                          'axiom.memtable_bytes=11960320',
                          'axiom.memtable_pipeline_budget_bytes=637534208',
                          '--axiom-memtable-bytes 11960320',
                          '--axiom-memtable-pipeline-budget-bytes 637534208',
                          'axiom.trlmap_governor_fpr=' + target,
                          '--axiom-target-fpr ' + target,
                          'axiom.page_cache_bytes=65536', 'axiom.disable_wal=true',
                          'prior_service_ticks', 'prior_ycsb_ticks',
                          'predecessor-incomplete', 'fresh-pool-header',
                          'sleep 30\nsleep 30', 'verify_workspace.py'):
                self.assertIn(token, text)
            self.assertNotIn('765460480', text)
            self.assertNotIn('40802189312', text)
        with self.assertRaises(RuntimeError):
            runner_text('eighth')

    def test_targets_are_checked_not_assumed(self):
        validator = module(validator_text())
        original = validator.Gates().fixture('axiom', 'A')
        for target in TARGETS.values():
            text = original.replace('trl_governor_fpr=0.05', 'trl_governor_fpr=' + target)
            report = validator.check_log(text.splitlines(), 'axiom', 'A',
                                        5000000000, 1000000000, target_fpr=target)
            self.assertEqual(report['axiom_target_fpr'], target)
            for wrong in (original, text.replace(target, '0.1')):
                with self.assertRaises(ValueError):
                    validator.check_log(wrong.splitlines(), 'axiom', 'A',
                                        5000000000, 1000000000, target_fpr=target)
            with self.assertRaises(ValueError):
                validator.check_log(text.splitlines(), 'axiom', 'A', 5000000000, 1000000000)

    def test_small_flushes_need_not_exceed_old_cutoff_but_must_fit(self):
        validator = module(workspace_text())
        config = '[flush-workspace] source=set-reservation fraction=1/1024\n'
        event = ('[axiom-flush-workspace] subject=bucket-0 lanes=4 '
                 'reserved_bytes=124416 limit_bytes=648704 '
                 'required_bytes=123456 input_bytes=1000000\n')
        self.assertEqual(validator.analyze(config + event)['validation'], 'PASS')
        self.assertEqual(validator.analyze(config + event)['above_old_cutoff_parallel_events'], 0)
        for bad in (config, event, config + event.replace('123456', '648705'),
                    config + event.replace('648704', '648705')):
            with self.assertRaises(ValueError):
                validator.analyze(bad)


if __name__ == '__main__':
    unittest.main(verbosity=2)
