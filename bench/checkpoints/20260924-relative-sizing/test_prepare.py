#!/usr/bin/env python3
"""Offline runner checks; no native launch or storage mutation."""
import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock
import prepare

class Tests(unittest.TestCase):
    def test_template_contract(self):
        text=(prepare.TEMPLATE/'runner.sh').read_text()
        subprocess.run(['bash','-n'],input=text,text=True,check=True)
        for token in ('device-identity','benchmark-lock','fresh-pool-header','predecessor-identity',
            'stop_authorization_exhausted','stopped-results.sha256','original-permissions',
            'axiom.memtable_pipeline_budget_bytes=637534208','axiom.page_cache_bytes=65536',
            'axiom.trlmap_governor_fpr=0.025',
            'reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1'):
            self.assertIn(token,text)
        self.assertEqual(text.count('validation=PASS\nelse'),1)
        changed=prepare.runner_text(text)
        self.assertIn(prepare.MARKER,changed)
        subprocess.run(['bash','-n'],input=changed,text=True,check=True)

    def test_explicit_completed_predecessor(self):
        root=pathlib.Path('/candidate')
        good=dict(root=str(root),candidate='relative-sizing',records=5000000000,
            operations=1000000000,sharing=False,qualification_only=False,
            binary_sha256='0'*64,unit='candidate.service')
        with mock.patch.object(prepare.campaign,'verify_completed',return_value=({'verified':True},{})) as check:
            self.assertEqual(prepare.full_predecessor(root,good),{'verified':True})
            self.assertEqual(check.call_count,1)
            for field,value in [('root','/wrong'),('records',10000000),('operations',20000000),
                ('candidate','wrong'),('sharing','true'),('sharing',None),('qualification_only',True)]:
                with self.subTest(field=field),self.assertRaises(RuntimeError):
                    prepare.full_predecessor(root,dict(good,**{field:value}))
            self.assertEqual(check.call_count,1)
            prepare.full_predecessor(root,dict(good,sharing=True))
            self.assertIs(check.call_args.args[2]['sharing'], True)

    def test_no_implicit_stopped_predecessor(self):
        with mock.patch.object(prepare.subprocess,'run') as launch:
            with self.assertRaises(RuntimeError): prepare.launch()
            launch.assert_not_called()

    def test_wrong_stopped_identity(self):
        with mock.patch.object(prepare.support,'fields',return_value={'service_pid':'1'}):
            with self.assertRaises(RuntimeError): prepare.stopped()

    def test_full_rejects_other_qualification(self):
        with tempfile.TemporaryDirectory() as name:
            root=pathlib.Path(name)
            (root/'candidate.json').write_text(json.dumps(dict(candidate='wrong',records=10000000,sharing=False)))
            with mock.patch.object(prepare.subprocess,'run') as launch:
                with self.assertRaises(RuntimeError): prepare.launch(root)
                launch.assert_not_called()

    def test_qualification_preserves_explicit_mode(self):
        with tempfile.TemporaryDirectory() as name:
            root = pathlib.Path(name)
            (root/'run.log').write_text(prepare.MARKER+'\n')
            for sharing in (False, True):
                good = dict(root=str(root), candidate='relative-sizing', revision=prepare.REVISION,
                    records=10000000, operations=20000000, qualification_only=True,
                    sharing=sharing, binary_sha256='0'*64, unit='qualification.service')
                with mock.patch.object(prepare.campaign, 'verify_completed',
                        return_value=({'verified':True}, {})) as check:
                    self.assertEqual(prepare.qualification_predecessor(root, good, sharing),
                                     {'verified':True})
                    self.assertIs(check.call_args.args[2]['sharing'], sharing)
                    for key, value in [('sharing', not sharing), ('sharing', str(sharing)),
                        ('root', '/wrong'), ('records', 5000000000), ('operations', 1000000000),
                        ('qualification_only', False), ('revision', 'v2'), ('revision','full-feeder-v3')]:
                        with self.subTest(sharing=sharing, key=key), self.assertRaises(RuntimeError):
                            prepare.qualification_predecessor(root, dict(good, **{key:value}), sharing)
                    self.assertEqual(check.call_count, 1)

    def test_queue_carries_qualification_mode(self):
        for sharing in (False, True):
            with tempfile.TemporaryDirectory() as name:
                root = pathlib.Path(name)
                (root/'candidate.json').write_text(json.dumps(dict(root=str(root),
                    candidate='relative-sizing', revision=prepare.REVISION, qualification_only=True,
                    sharing=sharing, unit='qualification.service')))
                with mock.patch.object(prepare.support, 'live',
                        return_value={'MainPID':'0', 'ActiveState':'inactive'}), \
                     mock.patch.object(prepare, 'launch', return_value={'root':'/successor'}) as launch:
                    prepare.await_full(root)
                    launch.assert_called_once_with(root, sharing=sharing)
                    self.assertEqual(json.loads((root/'next-run.json').read_text()), {'root':'/successor'})
                    with self.assertRaises(RuntimeError): prepare.await_full(root)
                    self.assertEqual(launch.call_count, 1)

if __name__=='__main__': unittest.main()
