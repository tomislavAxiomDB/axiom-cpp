#!/usr/bin/env python3
"""Offline stop-guard tests. All service/sudo calls use private mocks."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("stop_tracked_ycsb_run.sh")
MOCK = '''#!/bin/bash
printf '%s\\n' "$*" >> "$STOP_TEST_LOG"
if [[ $1 == --user ]]; then shift; fi
case $1 in
  show)
    if [[ $4 == ActiveState ]]; then
      if [[ -e $STOP_TEST_MARK ]]; then echo "$STOP_TEST_FINAL_STATE"; else echo active; fi
    elif [[ $4 == MainPID ]]; then
      if [[ -e $STOP_TEST_MARK ]]; then echo "$STOP_TEST_FINAL_PID"; else echo 12345; fi
    else exit 90; fi ;;
  stop) touch "$STOP_TEST_MARK" ;;
  *) exit 91 ;;
esac
'''


class StopGuard(unittest.TestCase):
    def run_guard(self, scope="user", unit="axiom-ycsb-postload-synthetic.service",
                  started="2026-09-21T05:00:00Z", state="RUNNING", expected_pid="12345",
                  final_state="inactive", final_pid="0"):
        with tempfile.TemporaryDirectory(prefix="axiom-stop-guard-test.") as directory:
            root = Path(directory)
            for name, contents in (("systemctl", MOCK),
                                   ("sudo", '#!/bin/bash\n[[ $1 == -n ]] || exit 92\nshift\nexec "$@"\n')):
                path = root / name
                path.write_text(contents)
                path.chmod(0o700)
            status = root / "status"
            status.write_text(f"state=RUNNING\nunit={unit}\nservice_pid=12345\n"
                              f"service_scope={scope}\nstarted_utc={started}\n"
                              f"result_dir={root}\nstate={state}\n")
            environment = dict(os.environ, PATH=str(root) + ":/usr/bin:/bin",
                               STOP_TEST_LOG=str(root / "calls"), STOP_TEST_MARK=str(root / "stopped"),
                               STOP_TEST_FINAL_STATE=final_state, STOP_TEST_FINAL_PID=final_pid)
            result = subprocess.run(["bash", str(SCRIPT), str(status), unit, expected_pid,
                                     "2026-09-21T05:10:00Z"], env=environment,
                                    capture_output=True, text=True)
            calls = (root / "calls").read_text() if (root / "calls").exists() else ""
            return result.returncode, calls, (root / "stopped").exists()

    def test_existing_user_service(self):
        code, calls, stopped = self.run_guard()
        self.assertEqual(code, 0)
        self.assertTrue(stopped)
        self.assertIn("--user stop ", calls)

    def test_explicit_native_system_service(self):
        code, calls, stopped = self.run_guard(
            scope="system", unit="axiom-ycsb-native-calibration-synthetic.service")
        self.assertEqual(code, 0)
        self.assertTrue(stopped)
        self.assertNotIn("--user", calls)

    def test_static_evaluation_service_keeps_exact_stop_guards(self):
        unit = "axiom-ycsb-eval-static-synthetic-m1-on.service"
        code, calls, stopped = self.run_guard(unit=unit)
        self.assertEqual(code, 0)
        self.assertTrue(stopped)
        self.assertIn("--user stop " + unit, calls)
        for changes in ({"expected_pid": "54321"}, {"started": "2026-09-21T05:11:00Z"},
                        {"scope": "system"}, {"state": "FAILED"}):
            with self.subTest(changes=changes):
                code, calls, stopped = self.run_guard(unit=unit, **changes)
                self.assertNotEqual(code, 0)
                self.assertFalse(stopped)
                self.assertNotIn("stop ", calls)

    def test_replacements_mismatches_and_terminal_state_are_rejected(self):
        for changes in ({"started": "2026-09-21T05:11:00Z"},
                        {"expected_pid": "54321"}, {"state": "STOPPED"},
                        {"scope": "system"}, {"scope": "invalid"},
                        {"unit": "unrelated.service"}):
            with self.subTest(changes=changes):
                code, calls, stopped = self.run_guard(**changes)
                self.assertNotEqual(code, 0)
                self.assertFalse(stopped)
                self.assertNotIn("stop ", calls)

    def test_competitor_evaluation_services_keep_exact_stop_guards(self):
        for kind in ('splinter-mixed', 'rocks-mixed', 'graph', 'relational', 'snapshot'):
            unit = f'axiom-ycsb-eval-{kind}-synthetic.service'
            code, calls, stopped = self.run_guard(unit=unit)
            self.assertEqual(code, 0)
            self.assertTrue(stopped)
            self.assertIn('--user stop ' + unit, calls)
            for changes in ({'expected_pid': '54321'}, {'started': '2026-09-21T05:11:00Z'},
                            {'scope': 'system'}, {'state': 'FAILED'}):
                with self.subTest(unit=unit, changes=changes):
                    code, calls, stopped = self.run_guard(unit=unit, **changes)
                    self.assertNotEqual(code, 0)
                    self.assertFalse(stopped)
                    self.assertNotIn('stop ', calls)

    def test_postload_series_keeps_exact_stop_guards(self):
        unit = 'axiom-series28b-20261020.service'
        code, calls, stopped = self.run_guard(unit=unit)
        self.assertEqual(code, 0)
        self.assertTrue(stopped)
        self.assertIn('--user stop ' + unit, calls)
        for changes in ({'expected_pid': '54321'}, {'started': '2026-09-21T05:11:00Z'},
                        {'scope': 'system'}, {'state': 'FAILED'}):
            with self.subTest(changes=changes):
                code, calls, stopped = self.run_guard(unit=unit, **changes)
                self.assertNotEqual(code, 0)
                self.assertFalse(stopped)
                self.assertNotIn('stop ', calls)

    def test_failed_exit_is_stopped_only_without_a_live_main_process(self):
        for state, pid, expected in [('failed', '0', 0), ('failed', '12345', 1),
                                     ('active', '0', 1), ('inactive', '12345', 1)]:
            with self.subTest(state=state, pid=pid):
                code, _, stopped = self.run_guard(final_state=state, final_pid=pid)
                self.assertEqual(code, expected)
                self.assertTrue(stopped)


if __name__ == "__main__":
    unittest.main()
