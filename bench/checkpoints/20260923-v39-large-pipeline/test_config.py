#!/usr/bin/env python3
"""Checks of the new frozen configuration; no DB access or workload launch."""
import copy
import json
import pathlib
import subprocess
import sys
import unittest

ROOT=pathlib.Path(sys.argv.pop(1)).resolve()
sys.path.insert(0,str(ROOT))
import arm
import controller
from verify_fold_policy import analyze


class ConfigurationTests(unittest.TestCase):
    def test_exact_requested_plan(self):
        plan=json.loads((ROOT/'campaign.json').read_text())
        controller.validate_plan(plan)
        self.assertEqual(controller.ORDER,('16x','32x','64x'))
        self.assertEqual(arm.MEMTABLE,{'16x':191365120,'32x':382730240,'64x':765460480})
        self.assertEqual(arm.PIPELINE,{'16x':10200547328,'32x':20401094656,'64x':40802189312})
        for key,value in [('order',['32x','64x']),('records',1_000_000_000),
                          ('cache_bytes',0),('workload','B'),('pipeline_bytes',{})]:
            bad=copy.deepcopy(plan);bad[key]=value
            with self.assertRaises(RuntimeError):controller.validate_plan(bad)

    def test_runner_configuration_and_guards(self):
        old=(ROOT/'runner.sh').read_text()
        for name in controller.ORDER:
            text=arm.transform_runner(old,name)
            subprocess.run(['bash','-n'],input=text,text=True,check=True)
            self.assertIn(f'axiom.memtable_bytes={arm.MEMTABLE[name]} ',text)
            self.assertIn(f'axiom.memtable_pipeline_budget_bytes={arm.PIPELINE[name]}',text)
            self.assertIn(f'--axiom-memtable-bytes {arm.MEMTABLE[name]} ',text)
            self.assertIn(f'--axiom-memtable-pipeline-budget-bytes {arm.PIPELINE[name]} ',text)
            for marker in ('axiom.page_cache_bytes=65536','axiom.disable_wal=true',
                           'export AXIOM_ROLLING_OVERSIZED_FOLD=1','predecessor-identity',
                           'predecessor-incomplete','fresh-pool-header','device-identity',
                           'sleep 30\nsleep 30','verify_fold_policy.py'):
                self.assertIn(marker,text)
        for name in ('1x','2x','8x','128x'):
            with self.assertRaises(ValueError):arm.transform_runner(old,name)

    def test_completed_predecessor_is_required(self):
        valid=dict(unit='fixture.service',state='EXITED',exit='0',validation='PASS',
                   permission_restore='PASS',service_pid='1',service_start_ticks='2',
                   ycsb_pid='3',ycsb_start_ticks='4',wrapper_pid='5')
        controller.terminal_fields(valid,'fixture.service')
        for key,value in [('exit','1'),('state','FAILED'),('validation','FAIL'),
                          ('permission_restore','FAIL'),('ycsb_start_ticks','')]:
            bad=dict(valid);bad[key]=value
            with self.assertRaises(RuntimeError):controller.terminal_fields(bad,'fixture.service')

    def test_corrected_policy_handles_preallocation_retries(self):
        config='[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages\n'
        claim=('[tiering] rolling-oversized-fold-claim source-tier=3 destination-tier=4 '
               'resident=57 incoming-runs=4 resident-pages=100 incoming-pages=400 exact-carry=0 '
               'existing-id-window=2 incoming-intermediate=0\n')
        allocation='[tiering] alloc-out bucket-56\n'
        commit='[tiering] rolling-oversized-fold-commit source-tier=3 out=bucket-56 retired-resident=57 bottom-untouched=0\n'
        self.assertEqual(analyze(config)['committed'],0)
        self.assertEqual(analyze(config+claim*2+allocation+commit)['preallocation_retries'],1)
        for text in (config+claim,config+claim+allocation+claim+commit,config+claim+allocation+commit*2):
            with self.assertRaises(ValueError):analyze(text)


if __name__=='__main__':unittest.main(verbosity=2)
