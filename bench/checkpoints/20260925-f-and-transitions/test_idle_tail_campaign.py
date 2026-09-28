import json
import pathlib
import subprocess
import tempfile
import unittest
from unittest import mock

import idle_tail_campaign as candidate
import qualify_idle_tail


class Gates(unittest.TestCase):
    def test_native_workload_client_precedence(self):
        self.assertEqual(qualify_idle_tail.run_clients({'loadthreadcount': '4', 'runthreadcount': '8'}), 8)
        self.assertEqual(qualify_idle_tail.run_clients({'threadcount': '96', 'runthreadcount': '8'}), 8)
        self.assertEqual(qualify_idle_tail.run_clients({'threadcount': '16'}), 16)
        self.assertEqual(qualify_idle_tail.run_clients({}), 1)
        with self.assertRaises(ValueError):
            qualify_idle_tail.run_clients({'runthreadcount': '0'})

    def test_candidate_changes_only_idle_policy(self):
        candidate.locality.configure()
        original = candidate.transition_inputs.axiom_runner()
        candidate.configure()
        changed = candidate.transition_inputs.axiom_runner()
        self.assertEqual(changed.replace(' -p axiom.page_cache_idle_tail_policy=retain-bounded', ''), original)
        subprocess.run(['bash', '-n'], input=changed, text=True, check=True)
        self.assertIn('flock -n 9', changed)
        self.assertIn('phase.locality.directions=forward,reverse,forward', changed)
        self.assertIn('loadthreadcount=16', changed)
        self.assertIn('phase.seed=2026092503', changed)

    def test_waits_for_entire_comparison_and_coordinator_exit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            with mock.patch.object(candidate, 'CURRENT', root), mock.patch.object(candidate.base, 'command') as command:
                status = root / 'status.json'
                status.write_text(json.dumps(dict(state='RUNNING', arm='rocks')))
                self.assertFalse(candidate.ready())
                command.assert_not_called()
                status.write_text(json.dumps(dict(state='LOCALITY_COMPLETE')))
                command.return_value = '123\n'
                self.assertFalse(candidate.ready())
                command.return_value = '0\n'
                self.assertTrue(candidate.ready())

    def test_failed_predecessor_does_not_authorize_successor(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            (root / 'status.json').write_text(json.dumps(dict(state='HALTED')))
            with mock.patch.object(candidate, 'CURRENT', root):
                with self.assertRaises(RuntimeError):
                    candidate.ready()


if __name__ == '__main__':
    unittest.main()
