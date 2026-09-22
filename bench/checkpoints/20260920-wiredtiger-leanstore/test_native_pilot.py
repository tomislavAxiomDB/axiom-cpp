#!/usr/bin/env python3
"""Offline pilot-scope/resource tests; no process, filesystem fixture or device."""
import unittest
import os
from unittest.mock import patch

from run_native_pilot import check_service, parse_resources, pilot_plan
from test_native_plan import candidate


def spec(engine):
    plan = candidate(engine)
    return dict(engine=engine, workload="A", kind="calibration", records=1_000_000,
                transactions=100_000, memory=plan["memory"], target_total_hwm_gib=7.3,
                timeout_seconds=3600, unit="axiom-ycsb-native-calibration-synthetic.service",
                database="/mnt/nvme1/axiom-native-pilot.synthetic/database",
                fixture_bytes=0 if engine == "wiredtiger" else 2 * 1024**4,
                prerequisite_results={engine: "a" * 64})


class PilotGuards(unittest.TestCase):
    def test_non_durable_pilot_is_explicitly_labeled(self):
        plan = pilot_plan(dict(spec("wiredtiger"), wal_enabled=False))
        self.assertFalse(plan["wal_enabled"])
        self.assertEqual(plan["durability_profile"], "WAL_DISABLED_CHECKPOINT_ONLY")
        with self.assertRaises(ValueError):
            pilot_plan(dict(spec("leanstore"), wal_enabled=False))

    def test_explicit_service_scope_and_exact_owner(self):
        for scope in ("user", "system"):
            data = dict(spec("wiredtiger"), service_scope=scope)
            self.assertEqual(pilot_plan(data)["engine"], "wiredtiger")
            with patch("run_native_pilot.subprocess.check_output",
                       return_value=f"MainPID={os.getpid()}\nKillMode=control-group\n") as query:
                check_service(data["unit"], scope)
                self.assertEqual("--user" in query.call_args.args[0], scope == "user")
        with self.assertRaises(RuntimeError):
            pilot_plan(dict(spec("wiredtiger"), service_scope="invalid"))
        with patch("run_native_pilot.subprocess.check_output",
                   return_value="MainPID=0\nKillMode=control-group\n"), self.assertRaises(RuntimeError):
            check_service(spec("wiredtiger")["unit"], "system")

    def test_two_explicit_memory_targets(self):
        for engine in ("wiredtiger", "leanstore"):
            for target in (7.3, 10.2):
                data = spec(engine)
                data["target_total_hwm_gib"] = target
                plan = pilot_plan(data)
                self.assertEqual(plan["kind"], "calibration")
                self.assertEqual(plan["memory_calibration"], "NOT_ESTABLISHED_BY_PLAN")

    def test_not_a_full_run_or_raw_device_runner(self):
        for engine in ("wiredtiger", "leanstore"):
            for key, value in (("kind", "scored_5b"), ("records", 5_000_000_000),
                               ("transactions", 1_000_000_000), ("records", True),
                               ("database", "/dev/nvme2n1"), ("database", "/mnt/nvme1/database"),
                               ("database", "/mnt/nvme1/axiom-native-pilot.synthetic/../database"),
                               ("target_total_hwm_gib", 6), ("unit", "other.service"),
                               ("timeout_seconds", 0), ("timeout_seconds", 100000)):
                data = spec(engine)
                data[key] = value
                with self.subTest(engine=engine, key=key, value=value), self.assertRaises((RuntimeError, ValueError)):
                    pilot_plan(data)

    def test_fixture_and_selected_build_provenance_required(self):
        for engine in ("wiredtiger", "leanstore"):
            for change in ({"fixture_bytes": -1}, {"fixture_bytes": True},
                           {"prerequisite_results": {}},
                           {"prerequisite_results": {"leanstore" if engine == "wiredtiger" else "wiredtiger": "a" * 64}},
                           {"prerequisite_results": {"wiredtiger": "a" * 64, "leanstore": "invalid"}}):
                with self.assertRaises(RuntimeError):
                    pilot_plan(dict(spec(engine), **change))
        with self.assertRaises(RuntimeError):
            pilot_plan(dict(spec("wiredtiger"), fixture_bytes=4096))
        data = spec("leanstore")
        for size in (0, 1, data["memory"]["virtual_gib"] * 1024**3, 4 * 1024**4):
            with self.assertRaises(RuntimeError):
                pilot_plan(dict(data, fixture_bytes=size))

    def test_unrelated_engine_is_not_a_prerequisite(self):
        for engine in ("wiredtiger", "leanstore"):
            data = spec(engine)
            self.assertEqual(set(data['prerequisite_results']), {engine})
            self.assertEqual(pilot_plan(data)['engine'], engine)

    def test_complete_whole_process_resources(self):
        lines = ["User time (seconds): 10", "System time (seconds): 2",
                 "Maximum resident set size (kbytes): 8000000", "Exit status: 0",
                 "Minor (reclaiming a frame) page faults: 10", "Major (requiring I/O) page faults: 0"]
        self.assertEqual(parse_resources(lines)["Maximum resident set size (kbytes)"], 8000000)
        for missing in range(len(lines)):
            with self.assertRaises(RuntimeError):
                parse_resources(lines[:missing] + lines[missing + 1:])
        for index, value in ((2, "nan"), (2, "inf"), (2, "0"), (1, "-1"), (3, "1")):
            changed = list(lines)
            changed[index] = changed[index].split(":")[0] + ": " + value
            with self.assertRaises(RuntimeError):
                parse_resources(changed)
        with self.assertRaises(RuntimeError):
            parse_resources(lines + [lines[0]])


if __name__ == "__main__":
    unittest.main()
