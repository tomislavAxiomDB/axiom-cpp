#!/usr/bin/env python3
import copy
import pathlib
import subprocess
import unittest

import controller
from arm import BINARY_SHA, MEMTABLE, PIPELINE, transform_runner
from verify_fold_policy import analyze

BASE = pathlib.Path('/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9')
CONFIG = '[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages\n'
CLAIM = ('[tiering] rolling-oversized-fold-claim source-tier=3 destination-tier=4 '
         'resident=57 incoming-runs=4 resident-pages=100 incoming-pages=400 exact-carry=0 '
         'existing-id-window=2 incoming-intermediate=0\n')
COMMIT = '[tiering] rolling-oversized-fold-commit source-tier=3 out=bucket-56 retired-resident=57 bottom-untouched=0\n'


def plan():
    return dict(order=list(controller.ORDER), operations=controller.EXPECTED_COUNTS,
        records=5_000_000_000, cache_bytes=65536, memtable_bytes=MEMTABLE, pipeline_bytes=PIPELINE,
        version='V39', workload='A', source_commit='e'*40, tag='abcd1234',
        unit='axiom-ycsb-v39-pipeline-sweep-5b-20260922-abcd1234.service', binary_sha256=BINARY_SHA,
        baselines={arm: {'2x': str(BASE)} for arm in controller.ORDER})


class SweepChecks(unittest.TestCase):
    def test_exact_requested_settings_and_shell_syntax(self):
        old = (BASE/'runner.sh').read_text()
        for arm in controller.ORDER:
            with self.subTest(arm=arm):
                text = transform_runner(old, arm)
                self.assertIn(f'-p axiom.memtable_bytes={MEMTABLE[arm]} ', text)
                self.assertIn(f'-p axiom.memtable_pipeline_budget_bytes={PIPELINE[arm]}', text)
                self.assertIn(f'--axiom-memtable-bytes {MEMTABLE[arm]} ', text)
                self.assertIn(f'--axiom-memtable-pipeline-budget-bytes {PIPELINE[arm]} ', text)
                self.assertIn('verify_fold_policy.py', text)
                subprocess.run(['bash','-n'], input=text, text=True, check=True)

    def test_reject_extra_arm_and_changed_template(self):
        old=(BASE/'runner.sh').read_text()
        for arm in ('2x','16x','A'):
            with self.assertRaises(ValueError): transform_runner(old,arm)
        with self.assertRaises(ValueError): transform_runner(old.replace('23920640','23920641'),'1x')

    def test_plan(self):
        controller.validate_plan(plan())
        for key,value in [('records',100_000_000),('cache_bytes',0),('order',['8x','1x','4x']),
                          ('workload','B'),('binary_sha256','0'*64),('pipeline_bytes',{})]:
            with self.subTest(key=key):
                config=copy.deepcopy(plan()); config[key]=value
                with self.assertRaises(RuntimeError): controller.validate_plan(config)

    def test_no_eligible_fold_is_valid(self):
        self.assertEqual(analyze(CONFIG)['committed'],0)
        with self.assertRaises(ValueError): analyze('')

    def test_legal_claims(self):
        for carry in ('0','1'):
            result=analyze(CONFIG+CLAIM.replace('exact-carry=0','exact-carry='+carry)+COMMIT)
            self.assertEqual(result['committed'],1)

    def test_reject_bad_claims(self):
        for text in (CONFIG+CLAIM, CONFIG+COMMIT, CONFIG+CLAIM+COMMIT+COMMIT,
                     CONFIG+CLAIM.replace('incoming-pages=400','incoming-pages=399')+COMMIT,
                     CONFIG+CLAIM.replace('destination-tier=4','destination-tier=5')+COMMIT,
                     CONFIG+CLAIM.replace('resident-pages=100','resident-pages=0')+COMMIT,
                     CONFIG+CLAIM.replace('existing-id-window=2','existing-id-window=3')+COMMIT):
            with self.assertRaises(ValueError): analyze(text)

    def test_predecessor_terminal_identity(self):
        good=dict(unit='test.service',state='EXITED',exit='0',validation='PASS',permission_restore='PASS',
                  service_pid='1',service_start_ticks='2',ycsb_pid='3',ycsb_start_ticks='4',wrapper_pid='5')
        controller.terminal_fields(good,'test.service')
        for key,value in [('state','STOPPED_BY_USER'),('exit','143'),('validation','FAIL'),
                          ('permission_restore','FAIL'),('service_start_ticks',''),('unit','other.service')]:
            bad=dict(good); bad[key]=value
            with self.assertRaises(RuntimeError): controller.terminal_fields(bad,'test.service')


if __name__ == '__main__':
    unittest.main(verbosity=2)
