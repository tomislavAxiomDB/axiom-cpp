#!/usr/bin/env python3
import copy
import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import controller
from arm import BINARY_SHA, MEMTABLE, PIPELINE, transform_runner
from verify_fold_policy import analyze
from continue_sweep import revalidate, runner_with_revalidation

BASE = pathlib.Path('/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9')
CONFIG = '[config] rolling_oversized_fold=1 incoming_to_resident_min=4 size_metric=data_pages\n'
CLAIM = ('[tiering] rolling-oversized-fold-claim source-tier=3 destination-tier=4 '
         'resident=57 incoming-runs=4 resident-pages=100 incoming-pages=400 exact-carry=0 '
         'existing-id-window=2 incoming-intermediate=0\n')
COMMIT = '[tiering] rolling-oversized-fold-commit source-tier=3 out=bucket-56 retired-resident=57 bottom-untouched=0\n'
ALLOC = '[tiering] alloc-out bucket-56\n'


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
            result=analyze(CONFIG+CLAIM.replace('exact-carry=0','exact-carry='+carry)+ALLOC+COMMIT)
            self.assertEqual(result['committed'],1)

    def test_preallocation_retries(self):
        result=analyze(CONFIG+CLAIM*9+ALLOC+COMMIT)
        self.assertEqual(result['claimed'],9)
        self.assertEqual(result['committed'],1)
        self.assertEqual(result['preallocation_retries'],8)
        self.assertEqual(analyze(CONFIG+(CLAIM+ALLOC+COMMIT)*2)['committed'],2)

    def test_retries_cannot_hide_started_or_changed_work(self):
        for text in (CONFIG+CLAIM+ALLOC+CLAIM+COMMIT,
                     CONFIG+CLAIM+CLAIM.replace('incoming-pages=400','incoming-pages=401')+ALLOC+COMMIT,
                     CONFIG+CLAIM+COMMIT,
                     CONFIG+CLAIM+ALLOC+ALLOC+COMMIT,
                     CONFIG+CLAIM+ALLOC.replace('56','55')+COMMIT):
            with self.assertRaises(ValueError): analyze(text)

    def test_reject_bad_claims(self):
        for text in (CONFIG+CLAIM, CONFIG+COMMIT, CONFIG+CLAIM+ALLOC+COMMIT+COMMIT,
                     CONFIG+CLAIM.replace('incoming-pages=400','incoming-pages=399')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('destination-tier=4','destination-tier=5')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('resident-pages=100','resident-pages=0')+ALLOC+COMMIT,
                     CONFIG+CLAIM.replace('existing-id-window=2','existing-id-window=3')+ALLOC+COMMIT):
            with self.assertRaises(ValueError): analyze(text)

    def test_continuation_retains_guards_and_exact_configuration(self):
        for arm in ('4x','8x'):
            original=transform_runner((BASE/'runner.sh').read_text(),arm)
            changed=runner_with_revalidation(original,pathlib.Path('/tmp/frozen/continue_sweep.py'))
            subprocess.run(['bash','-n'],input=changed,text=True,check=True)
            self.assertIn('--verify-predecessor "$predecessor" "$prior_unit"',changed)
            self.assertEqual(original[original.index('(cd "$study"'):],
                             changed[changed.index('(cd "$study"'):])
            self.assertEqual(original[:original.index('case ${predecessor_terminal_kind')],
                             changed[:changed.index('case ${predecessor_terminal_kind')])
            with self.assertRaises(RuntimeError): runner_with_revalidation(changed,pathlib.Path('/tmp/x'))

    def test_revalidation_keeps_native_failure_distinct_and_proof_roundtrips(self):
        with tempfile.TemporaryDirectory(prefix='v39-checker-test.') as temp:
            root=pathlib.Path(temp).resolve()
            state=dict(unit='fixture.service',result_dir=str(root),state='EXITED',exit='1',
                       validation='FAIL',permission_restore='PASS',service_pid='2147483645',
                       ycsb_pid='2147483646',wrapper_pid='2147483647',
                       service_start_ticks='1',ycsb_start_ticks='2')
            (root/'tracked-service.status').write_text(''.join(f'{k}={v}\n' for k,v in state.items()))
            (root/'time.log').write_text('Exit status: 0\n')
            (root/'summary.json').write_text(json.dumps(dict(validation='PASS',records=5_000_000_000,
                transactions=1_000_000_000,workload='A',cache_capacity_bytes=65536,wal_enabled=False)))
            (root/'run.log').write_text(CONFIG+CLAIM*2+ALLOC+COMMIT)
            (root/'service.log').write_text('Traceback (most recent call last):\n'
                'ValueError: uncommitted or unclaimed fold\n')
            (root/'verify_fold_policy.py').write_text("raise ValueError('uncommitted or unclaimed fold')\n")
            names=sorted(p.name for p in root.iterdir())
            hashes=subprocess.check_output(['sha256sum',*names],cwd=root,text=True)
            for name in ('input.sha256','manifest.sha256','completed-results.sha256'):
                (root/name).write_text(hashes)
            with mock.patch.object(controller,'live',return_value={'MainPID':'0','ActiveState':'inactive'}):
                _,_,proof=revalidate(root,'fixture.service')
                self.assertEqual(proof,json.loads(json.dumps(proof)))
                self.assertEqual(proof['native_exit'],0)
                self.assertEqual(proof['original_service_exit'],1)
                self.assertEqual(proof['corrected_policy']['preallocation_retries'],1)
                # A changed native result first fails the original hash gate.
                (root/'time.log').write_text('Exit status: 1\n')
                with self.assertRaises(RuntimeError): revalidate(root,'fixture.service')
                # Even internally consistent manifests cannot bless native failure.
                hashes=subprocess.check_output(['sha256sum',*names],cwd=root,text=True)
                for name in ('input.sha256','manifest.sha256','completed-results.sha256'):
                    (root/name).write_text(hashes)
                with self.assertRaisesRegex(RuntimeError,'native process did not succeed'):
                    revalidate(root,'fixture.service')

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
