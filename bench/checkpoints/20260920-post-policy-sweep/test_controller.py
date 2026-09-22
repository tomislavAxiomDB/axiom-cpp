#!/usr/bin/env python3
"""Pure/dummy-file safety and accounting tests; never launches a benchmark."""
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

import controller

PROGRESS = pathlib.Path(__file__).resolve().parents[1] / "20260919-young-run/progress.py"


def plan():
    return dict(order=list("ABCDF"), operations=dict(controller.EXPECTED_COUNTS),
                records=5_000_000_000, cache_bytes=65536, tag="Abcd1234",
                unit="axiom-ycsb-post-policy-sweep-5b-20260920-Abcd1234.service",
                binary_sha256="a" * 64,
                baselines={letter: {name: "/dummy" for name in
                           (("original", "young") if letter in "BD" else ("original",))}
                           for letter in "ABCDF"})


def terminal():
    return dict(unit="expected.service", state="EXITED", exit="0", validation="PASS",
                permission_restore="PASS", service_pid="111", service_start_ticks="222",
                ycsb_pid="333", ycsb_start_ticks="444", wrapper_pid="555")


class QueueGates(unittest.TestCase):
    def exercise_queue(self, fail_letter=None):
        with tempfile.TemporaryDirectory(prefix="axiom-sweep-flow-test-") as temporary:
            root = pathlib.Path(temporary)
            cfg = plan()
            cfg.update(initial_predecessor="/dummy", initial_predecessor_unit="expected.service")
            (root / "campaign.json").write_text(json.dumps(cfg))
            prepared = []

            def prepare(config, letter, predecessor, prior):
                prepared.append(letter)
                return root / letter, f"{letter}.service"

            def live(unit):
                return {"MainPID": str(os.getpid()), "ActiveState": "active"} if unit == cfg["unit"] else {"MainPID": "0", "ActiveState": "inactive"}

            def verify(directory, unit, letter=None):
                if letter == fail_letter and letter is not None:
                    raise RuntimeError("fixture validation failure")
                status = terminal()
                status["unit"] = unit
                return status, {"metrics": {"Run throughput(ops/sec)": 123}}

            with mock.patch.object(controller, "ROOT", root), \
                 mock.patch.object(controller, "command", return_value=cfg["binary_sha256"] + " ycsb"), \
                 mock.patch.object(controller, "live", side_effect=live), \
                 mock.patch.object(controller, "verify_completed", side_effect=verify), \
                 mock.patch.object(controller, "prepare_arm", side_effect=prepare), \
                 mock.patch.object(controller, "launch_arm") as launch, \
                 mock.patch.object(controller, "compare_completed", return_value={}), \
                 mock.patch("builtins.print"):
                if fail_letter:
                    with self.assertRaisesRegex(RuntimeError, "fixture validation failure"):
                        controller.main()
                else:
                    controller.main()
            return prepared, launch.call_count, json.loads((root / "campaign-status.json").read_text())

    def test_serial_order_and_complete(self):
        prepared, launches, status = self.exercise_queue()
        self.assertEqual(prepared, list("ABCDF"))
        self.assertEqual(launches, 5)
        self.assertEqual(status["state"], "COMPLETE")
        self.assertEqual(list(status["completed"]), list("ABCDF"))

    def test_failed_b_never_launches_c_or_retries(self):
        prepared, launches, status = self.exercise_queue("B")
        self.assertEqual(prepared, list("AB"))
        self.assertEqual(launches, 2)
        self.assertEqual(status["state"], "HALTED")
        self.assertEqual(status["active_arm"], "B")
        self.assertEqual(list(status["completed"]), ["A"])

    def test_exact_plan(self):
        controller.validate_plan(plan())
        for key, value in (("order", list("ABCDE")), ("records", 50_000_000),
                           ("cache_bytes", 655360), ("unit", "other.service")):
            bad = plan()
            bad[key] = value
            with self.assertRaises(RuntimeError):
                controller.validate_plan(bad)
        bad = plan()
        bad["operations"]["C"] = 1_000_000_000
        with self.assertRaisesRegex(RuntimeError, "counts"):
            controller.validate_plan(bad)

    def test_failed_or_incomplete_predecessor_never_passes(self):
        controller.terminal_fields(terminal(), "expected.service")
        for key, value in (("state", "RUNNING"), ("exit", "143"), ("validation", "FAIL"),
                           ("permission_restore", "FAIL"), ("unit", "replacement.service"),
                           ("service_pid", "0"), ("ycsb_start_ticks", "")):
            bad = terminal()
            bad[key] = value
            with self.assertRaises(RuntimeError):
                controller.terminal_fields(bad, "expected.service")

    def test_prepared_arm_binds_exact_predecessor_and_refuses_reuse(self):
        with tempfile.TemporaryDirectory(prefix="axiom-sweep-queue-test-") as temporary:
            root = pathlib.Path(temporary)
            (root / "runs").mkdir()
            prior = root / "prior"
            prior.mkdir()
            for name in ("tracked-service.status", "completed-results.sha256", "summary.json", "run-identity.env"):
                (prior / name).write_text("fixture\n")
            for name in ("runner.sh", "progress.py", "validate.py", "sample_process_system_io.sh", "ycsb"):
                (root / name).write_text("fixture\n")
            with mock.patch.object(controller, "ROOT", root):
                result, unit = controller.prepare_arm(plan(), "F", prior, terminal())
                identity = controller.fields(result / "run-identity.env")
                self.assertEqual(identity["prior_ycsb_pid"], "333")
                self.assertEqual(identity["predecessor_terminal_kind"], "completed")
                self.assertEqual(identity["workload"], "F")
                self.assertIn("-sweep-f-5b-", unit)
                self.assertEqual(json.loads((result / "launch.json").read_text())["operations"], 1_000_000_000)
                self.assertEqual((result / "ycsb").stat().st_ino, (root / "ycsb").stat().st_ino)
                subprocess.run(("sha256sum", "-c", "input.sha256"), cwd=result,
                               check=True, stdout=subprocess.DEVNULL)
                with self.assertRaises(FileExistsError):
                    controller.prepare_arm(plan(), "F", prior, terminal())

    def test_detached_launch_has_restore_hook_and_no_memory_override(self):
        with tempfile.TemporaryDirectory(prefix="axiom-sweep-launch-test-") as temporary:
            result = pathlib.Path(temporary)
            with mock.patch.object(controller, "live", return_value={"MainPID": "0", "ActiveState": "inactive"}), \
                 mock.patch.object(controller, "command", return_value="") as command:
                controller.launch_arm(result, "unit.service")
            launch = command.call_args_list[0].args
            self.assertEqual(launch[0], "systemd-run")
            self.assertIn("--property=LimitNOFILE=1048576", launch)
            self.assertTrue(any("ExecStopPost=" in arg and "--restore-after-stop" in arg for arg in launch))
            self.assertFalse(any("MemoryMax=" in arg or "MemorySwapMax=" in arg for arg in launch))


class ProgressAccounting(unittest.TestCase):
    def report(self, letter, body):
        with tempfile.TemporaryDirectory(prefix="axiom-sweep-progress-test-") as temporary:
            root = pathlib.Path(temporary)
            shutil.copy2(PROGRESS, root / "progress.py")
            (root / "tracked-service.status").write_text(f"state=RUNNING\nworkload_letter={letter}\n")
            (root / "run.log").write_text(body)
            return json.loads(subprocess.check_output(("python3", str(root / "progress.py")), text=True))

    def test_f_counts_transactions_not_read_plus_update_calls(self):
        report = self.report("F", "Run threads: 96\n"
                             "2026-09-20 00:00:00 0 sec: 0 operations; [READ: Count=0] [UPDATE: Count=0]\n"
                             "2026-09-20 00:01:00 60 sec: 1500000 operations; [READ: Count=1000000] [UPDATE: Count=500000]\n")
        progress = report["progress"]
        self.assertEqual(progress["operations"], 1_000_000)
        self.assertEqual(progress["operation_calls"], 1_500_000)
        self.assertAlmostEqual(progress["recent_ops_s"], 1_000_000 / 60)

    def test_f_load_and_c_read_accounting_unchanged(self):
        report = self.report("F", "2026-09-20 00:01:00 60 sec: 1000000 operations; [INSERT: Count=1000000]\n")
        self.assertEqual(report["progress"]["kind"], "LOAD")
        self.assertEqual(report["progress"]["operations"], 1_000_000)
        report = self.report("C", "2026-09-20 00:01:00 60 sec: 1000000 operations; [READ: Count=1000000]\n")
        self.assertEqual(report["progress"]["operations"], 1_000_000)
        self.assertEqual(report["progress"]["kind"], "WORKLOAD")


if __name__ == "__main__":
    unittest.main()
