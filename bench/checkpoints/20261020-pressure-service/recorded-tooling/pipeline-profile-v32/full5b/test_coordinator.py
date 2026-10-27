#!/usr/bin/env python3
"""Deterministic coordinator checks with fake systemd/arms; no engine or device access."""
import json
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import patch
sys.dont_write_bytecode = True
import coordinator as c

ORDER = ['a5b','b5b','c5b','d5b','e5b','f5b']
NOW = '2026-10-23T10:00:00Z'


class CoordinatorTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='axiom-sequence-test-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.patches = [patch.object(c, 'P', self.root), patch.object(c, 'D', self.root / 'preserved'), patch.object(c, 'interrupted', None),
                       patch.object(c, 'utc', return_value=NOW), patch.object(c, 'ticks', return_value=12345),
                       patch.object(c, 'service', return_value={'MainPID': str(c.os.getpid()), 'ActiveState':'active'})]
        for mock in self.patches:
            mock.start(); self.addCleanup(mock.stop)
        (self.root/'preserved').mkdir()
        for name in ('comparison.json','comparison.csv','comparison.txt','tx-comparison.csv'):
            (self.root/name).write_text('test report\n')
        c.save(self.root/'plan.json', {'order': ORDER})
        self.identity = {'unit':c.UNIT,'pid':c.os.getpid(),'start_ticks':12345,'started_utc':NOW}
        self.launched=[];self.validated=[]

    def campaign(self, behavior=None):
        def launch(name):
            self.assertEqual(self.validated, ORDER[:len(self.launched)])
            self.launched.append(name)
        def await_arm(name,state):
            state['active'].update(controller_pid=100+len(self.launched),controller_start_ticks=900+len(self.launched),
                started_utc=NOW,native={'native_pid':200+len(self.launched),'native_start_ticks':1200+len(self.launched)})
            if behavior:
                behavior(name,state)
        fake_report=types.SimpleNamespace(write_report=lambda require_complete=False:None)
        with patch.object(c,'verify_packet'), patch.object(c.guard,'validate_plan'), patch.object(c.guard,'verify_references'), \
             patch.object(c.guard,'validate_predecessor'),patch.object(c.guard,'validate_arm_predecessor'), \
             patch.object(c.guard,'validate_completed_arm',side_effect=lambda name:self.validated.append(name)), \
             patch.object(c,'launch_arm',side_effect=launch),patch.object(c,'await_arm',side_effect=await_arm), \
             patch.dict(sys.modules,{'report':fake_report}):
            c.run_sequence()

    def test_ordered_success(self):
        self.campaign()
        state=c.guard.read(self.root/'series-status.json')
        self.assertEqual(self.launched,ORDER);self.assertEqual(self.validated,ORDER)
        self.assertEqual(state['state'],'PASS');self.assertEqual(state['completed'],ORDER)
        self.assertEqual(state['history'][-1]['native']['native_pid'],206)

    def test_failure_never_retries_or_advances(self):
        def behavior(name,state):
            if name=='b5b':raise RuntimeError('simulated counter failure')
        with self.assertRaisesRegex(RuntimeError,'counter failure'):self.campaign(behavior)
        self.assertEqual(self.launched,['a5b','b5b']);self.assertEqual(self.validated,['a5b'])
        self.assertEqual(c.guard.read(self.root/'series-status.json')['state'],'FAILED')

    def test_pause_finishes_current_and_blocks_successor(self):
        def behavior(name,state):
            c.save(self.root/'control-request.json',{'coordinator':state['coordinator'],'action':'PAUSE','requested_utc':NOW})
        self.campaign(behavior)
        state=c.guard.read(self.root/'series-status.json')
        self.assertEqual(self.launched,['a5b']);self.assertEqual(self.validated,['a5b'])
        self.assertEqual(state['state'],'PAUSED');self.assertEqual(state['completed'],['a5b'])
        self.assertEqual(c.guard.read(c.D/'v32-full5b-series-status.json')['state'],'PAUSED')
        self.assertTrue((c.D/'v32-full5b-history/after-a5b/export.json').exists())

    def test_stop_does_not_complete_or_advance_current(self):
        def behavior(name,state):raise c.Halt('STOPPED',{'action':'STOP'})
        self.campaign(behavior)
        state=c.guard.read(self.root/'series-status.json')
        self.assertEqual(self.launched,['a5b']);self.assertEqual(self.validated,[])
        self.assertEqual(state['state'],'STOPPED');self.assertEqual(state['active']['name'],'a5b')
        self.assertEqual(c.guard.read(c.D/'v32-full5b-series-status.json')['state'],'STOPPED')

    def running(self):
        c.save(self.root/'series-status.json',{'state':'RUNNING','coordinator':self.identity,
            'active':{'name':'a5b','controller_pid':4321,'native':{'native_pid':4322,'native_start_ticks':5678}}})

    def test_stale_coordinator_pid_refused_before_request(self):
        self.running()
        with self.assertRaises(AssertionError):c.request_control('PAUSE',self.identity['pid']+1,12345,NOW)
        self.assertFalse((self.root/'control-request.json').exists())

    def test_stale_request_time_refused_before_request(self):
        self.running()
        with self.assertRaises(AssertionError):c.request_control('PAUSE',self.identity['pid'],12345,'2026-10-23T09:59:59Z')
        self.assertFalse((self.root/'control-request.json').exists())

    def test_request_bound_to_other_launch_blocks_advance(self):
        old=dict(self.identity,start_ticks=12344)
        c.save(self.root/'control-request.json',{'coordinator':old,'action':'PAUSE','requested_utc':NOW})
        with self.assertRaisesRegex(AssertionError,'another coordinator'):c.check_advance(self.identity)

    def test_stop_records_no_successor_before_exact_guard(self):
        self.running()
        def stop(command,**kwargs):
            request=c.guard.read(self.root/'control-request.json')
            self.assertEqual(request['stop_target']['controller_pid'],4321)
            with self.assertRaises(c.Halt):c.check_advance(self.identity)
            self.assertEqual(command,[c.STOP_GUARD,str(self.root/'a5b/tracked-service.status'),
                'axiom-ycsb-eval-static-a5b-pipeline-profile-v32-full5b.service','4321',NOW])
            return types.SimpleNamespace(returncode=0,stdout='exact stopped',stderr='')
        with patch.object(c.subprocess,'run',side_effect=stop):
            c.request_control('STOP',self.identity['pid'],12345,NOW,'a5b',4321)
        self.assertEqual(c.guard.read(self.root/'control-result.json')['state'],'PASS')

    def test_refused_child_stop_keeps_coordinator_halted(self):
        self.running()
        with patch.object(c.subprocess,'run',return_value=types.SimpleNamespace(returncode=2,stdout='',stderr='PID mismatch')):
            with self.assertRaisesRegex(RuntimeError,'halt remains'):
                c.request_control('STOP',self.identity['pid'],12345,NOW,'a5b',4320)
        self.assertEqual(c.guard.read(self.root/'control-result.json')['state'],'REFUSED_OR_FAILED')
        with self.assertRaises(c.Halt):c.check_advance(self.identity)

    def test_pause_can_escalate_to_exact_stop_without_erasing_request(self):
        self.running()
        c.request_control('PAUSE',self.identity['pid'],12345,NOW)
        with patch.object(c.subprocess,'run',return_value=types.SimpleNamespace(returncode=0,stdout='',stderr='')):
            c.request_control('STOP',self.identity['pid'],12345,NOW,'a5b',4321)
        request=c.guard.read(self.root/'control-request.json')
        self.assertEqual(request['action'],'STOP');self.assertEqual(request['prior_request']['action'],'PAUSE')

    def test_pass_file_cannot_override_failed_service(self):
        packet=self.root/'a5b';packet.mkdir()
        c.save(packet/'run-status.json',{'state':'PASS','controller_pid':4321,'started_utc':NOW})
        state={'state':'RUNNING','coordinator':self.identity,'active':{'name':'a5b','unit':'test'}}
        with patch.object(c,'service',return_value={'MainPID':'0','ActiveState':'failed','Result':'signal','ExecMainStatus':'15'}):
            with self.assertRaises(AssertionError):c.await_arm('a5b',state)

    def test_controller_failure_is_not_treated_as_completion(self):
        packet=self.root/'a5b';packet.mkdir()
        c.save(packet/'run-status.json',{'state':'FAILED','error':'memory invariant failed'})
        state={'state':'RUNNING','coordinator':self.identity,'active':{'name':'a5b','unit':'test'}}
        with self.assertRaisesRegex(RuntimeError,'memory invariant failed'):c.await_arm('a5b',state)

    def test_signal_blocks_next_launch(self):
        with patch.object(c,'interrupted',{'signal':15}):
            with self.assertRaises(c.Halt):c.check_advance(self.identity)

    def test_completed_arm_and_final_export_preserve_small_outputs(self):
        payloads={'comparison.json':'{"complete":false}\n','comparison.csv':'arm,state\nA,PENDING\n',
                  'comparison.txt':'A pending\n','tx-comparison.csv':'engine,state\nAxiom,PENDING\n'}
        for name,data in payloads.items():(self.root/name).write_text(data)
        with patch.object(c.guard,'digest',side_effect=AssertionError('archive rehash is forbidden in exporter')):
            self.campaign()
        for name,data in payloads.items():
            self.assertEqual((c.D/('v32-full5b-'+name)).read_text(),data)
            for arm in ORDER:
                self.assertEqual((c.D/'v32-full5b-history'/('after-'+arm)/name).read_text(),data)
        self.assertEqual(c.guard.read(c.D/'v32-full5b-series-status.json')['state'],'PASS')
        self.assertIn('state=EXITED',(c.D/'v32-full5b-tracked-service.status').read_text())
        self.assertEqual(c.guard.read(c.D/'v32-full5b-export.json')['event'],'final-pass')

    def test_failed_campaign_and_late_stop_receipt_are_exported(self):
        def behavior(name,state):raise RuntimeError('simulated failed arm')
        with self.assertRaisesRegex(RuntimeError,'failed arm'):self.campaign(behavior)
        self.assertEqual(c.guard.read(c.D/'v32-full5b-series-status.json')['state'],'FAILED')
        self.assertEqual(c.guard.read(c.D/'v32-full5b-export.json')['event'],'final-failed')
        self.running()
        with patch.object(c.subprocess,'run',return_value=types.SimpleNamespace(returncode=2,stdout='',stderr='PID mismatch')):
            with self.assertRaisesRegex(RuntimeError,'halt remains'):
                c.request_control('STOP',self.identity['pid'],12345,NOW,'a5b',4320)
        self.assertEqual(c.guard.read(c.D/'v32-full5b-control-result.json')['state'],'REFUSED_OR_FAILED')
        self.assertEqual(c.guard.read(c.D/'v32-full5b-control-request.json')['stop_target']['controller_pid'],4320)
        self.assertEqual(c.guard.read(c.D/'v32-full5b-export.json')['event'],'control-stop')

    def test_export_failure_blocks_successor(self):
        with patch.object(c,'preserve_progress',side_effect=OSError('preservation storage unavailable')):
            with self.assertRaisesRegex(OSError,'preservation storage'):self.campaign()
        self.assertEqual(self.launched,['a5b'])
        self.assertEqual(c.guard.read(self.root/'series-status.json')['state'],'FAILED')

    def test_missing_completed_report_blocks_successor(self):
        def behavior(name,state):(self.root/'comparison.csv').unlink()
        with self.assertRaisesRegex(AssertionError,'report files are missing'):self.campaign(behavior)
        self.assertEqual(self.launched,['a5b'])
        self.assertEqual(c.guard.read(c.D/'v32-full5b-series-status.json')['state'],'FAILED')
        self.assertIn('comparison.csv',c.guard.read(c.D/'v32-full5b-export.json')['absent'])

    def test_existing_campaign_cannot_implicitly_resume(self):
        self.running()
        with self.assertRaisesRegex(AssertionError,'no implicit resume'):self.campaign()
        self.assertEqual(self.launched,[])


if __name__=='__main__':unittest.main()
