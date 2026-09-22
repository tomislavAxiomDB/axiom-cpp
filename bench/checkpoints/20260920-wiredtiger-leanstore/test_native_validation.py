#!/usr/bin/env python3
"""Synthetic log tests only; does not execute either engine."""
import unittest

from validate_native import MIX, OPERATIONS, check_log, check_plan


def fixture(engine, letter, kind="calibration"):
    records = 5_000_000_000 if kind == "scored_5b" else 1_000_000
    transactions = OPERATIONS[letter] if kind == "scored_5b" else 100_000
    load_clients = 16 if engine == "wiredtiger" else 96
    # Deliberately synthetic: real expected lines must come from the frozen plan.
    config = ["db config: synthetic=true", "table config: synthetic=true"] if engine == "wiredtiger" else [
        "LEANSTORE_CONFIG synthetic=true"]
    plan = dict(engine=engine, workload=letter, kind=kind, records=records,
                wal_enabled=True, durability_profile="LOGGED_ASYNC_COMMIT",
                transactions=transactions, load_clients=load_clients, run_clients=96,
                expected_config_lines=config)
    counts = {op: int(fraction * transactions) for op, fraction in MIX[letter].items()}
    blocks = " ".join(f"[{op}: Count={count} Avg=1]" for op, count in counts.items())
    lines = config + [f"Load threads: {load_clients}",
        f"1 sec: {records} operations; [INSERT: Count={records} Avg=1]",
        "Load runtime(sec): 1000", f"Load operations(ops): {records}",
        f"Load throughput(ops/sec): {records / 1000}", "Load-to-run transition(sec): 0.01",
        "Run threads: 96", f"1 sec: {sum(counts.values())} operations; {blocks}",
        "Run runtime(sec): 100", f"Run operations(ops): {transactions}",
        f"Run throughput(ops/sec): {transactions / 100}"]
    if engine == "leanstore":
        lines.append("LEANSTORE_FINAL data_gib=1 allocated_gib=2 wal_gib=1 drained=true")
    lines.append("Run cleanup(sec): 1")
    return plan, "\n".join(lines)


class LogGates(unittest.TestCase):
    def test_all_workloads_and_scopes(self):
        for engine in ("wiredtiger", "leanstore"):
            for letter in MIX:
                for kind in ("qualification", "calibration", "scored_5b"):
                    with self.subTest(engine=engine, letter=letter, kind=kind):
                        plan, log = fixture(engine, letter, kind)
                        result = check_log(log.splitlines(), plan)
                        self.assertEqual(result["log_validation"], "PASS")
                        self.assertEqual(result["kind"], kind)
                        self.assertNotIn("validation", result)

    def test_failed_calls_and_invalid_metrics(self):
        for engine in ("wiredtiger", "leanstore"):
            for letter in MIX:
                plan, log = fixture(engine, letter)
                for op in ("READ", "INSERT", "UPDATE", "SCAN"):
                    with self.assertRaises(ValueError):
                        check_log((log + f"\n[{op}_FAILED: Count=1 Avg=1]").splitlines(), plan)
                for old, new in (("Run threads: 96", "Run threads: 40"),
                                 ("Run runtime(sec): 100", "Run runtime(sec): 200"),
                                 ("Run cleanup(sec): 1", "Run cleanup(sec): nan"),
                                 ("Run cleanup(sec): 1", ""),
                                 ("Load operations(ops): 1000000", "Load operations(ops): 999999"),
                                 ("Load-to-run transition(sec): 0.01", ""),
                                 ("synthetic=true", "synthetic=false")):
                    with self.subTest(engine=engine, letter=letter, old=old), self.assertRaises(ValueError):
                        check_log(log.replace(old, new).splitlines(), plan)

    def test_duplicate_config_or_missing_final_heartbeat(self):
        for engine in ("wiredtiger", "leanstore"):
            plan, log = fixture(engine, "A")
            with self.assertRaises(ValueError):
                check_log((log + "\n" + plan["expected_config_lines"][0]).splitlines(), plan)
            lines = [line for line in log.splitlines() if "[READ:" not in line]
            with self.assertRaises(ValueError):
                check_log(lines, plan)
            other = "LEANSTORE_CONFIG unexpected=true" if engine == "wiredtiger" else "db config: unexpected=true"
            with self.assertRaises(ValueError):
                check_log((log + "\n" + other).splitlines(), plan)

    def test_f_counts_transactions_not_engine_calls(self):
        plan, log = fixture("wiredtiger", "F")
        report = check_log(log.splitlines(), plan)
        self.assertEqual(report["transactions"], 100_000)
        self.assertEqual(sum(report["workload_calls"].values()), 150_000)
        with self.assertRaises(ValueError):
            check_log(log.replace("150000 operations;", "100000 operations;").splitlines(), plan)

    def test_lean_drain_and_storage_accounting(self):
        plan, log = fixture("leanstore", "A")
        for old, new in (("drained=true", "drained=false"), ("wal_gib=1", "wal_gib=nan"),
                         ("allocated_gib=2", "allocated_gib=0.5"),
                         ("LEANSTORE_FINAL ", "MISSING_FINAL ")):
            with self.subTest(old=old), self.assertRaises(ValueError):
                check_log(log.replace(old, new).splitlines(), plan)

    def test_small_pilot_cannot_be_scored_as_5b(self):
        for engine in ("wiredtiger", "leanstore"):
            plan, _ = fixture(engine, "A")
            with self.assertRaises(ValueError):
                check_plan(dict(plan, kind="scored_5b"))
            for changes in (dict(records=True), dict(transactions=0), dict(kind=""),
                            dict(expected_config_lines=[]), dict(run_clients=40),
                            dict(load_clients=20)):
                with self.assertRaises(ValueError):
                    check_plan(dict(plan, **changes))


if __name__ == "__main__":
    unittest.main()
