#!/usr/bin/env python3
"""Offline planner checks: no engine, compiler, device or database access."""
import unittest

from native_plan import MIX, arguments, make_plan
from validate_native import OPERATIONS, check_log
from test_native_validation import fixture


def candidate(engine, letter="A", kind="calibration"):
    # These are synthetic test inputs, NOT selected benchmark memory tiers.
    memory = {"cache_mib": 4321} if engine == "wiredtiger" else {
        "buffer_gib": 3, "virtual_gib": 1536, "wal_buffer_mib": 2,
        "txn_queue_mib": 2, "metadata_bytes_per_data_page": 24}
    records = 5_000_000_000 if kind == "scored_5b" else 1_000_000
    transactions = OPERATIONS[letter] if kind == "scored_5b" else 100_000
    return make_plan(engine, letter, kind, records, transactions,
                     "/mnt/nvme1/synthetic-only/database", memory)


class NativePlans(unittest.TestCase):
    def test_wal_disabled_is_explicit_separate_diagnostic(self):
        base = candidate("wiredtiger")
        plan = make_plan("wiredtiger", "A", "calibration", base["records"],
                         base["transactions"], base["database"], base["memory"],
                         base["load_clients"], wal_enabled=False)
        self.assertFalse(plan["wal_enabled"])
        self.assertEqual(plan["durability_profile"], "WAL_DISABLED_CHECKPOINT_ONLY")
        before, after = base["properties"], plan["properties"]
        self.assertEqual({key for key in before if before[key] != after[key]},
                         {"wiredtiger.connection_config"})
        self.assertEqual(after["wiredtiger.connection_config"],
                         before["wiredtiger.connection_config"].replace(
                             "log=(enabled=true,", "log=(enabled=false,", 1))
        arguments(plan, "/absolute/synthetic/ycsb")
        old, log = fixture("wiredtiger", "A")
        for before_line, after_line in zip(old["expected_config_lines"], plan["expected_config_lines"]):
            log = log.replace(before_line, after_line)
        report = check_log(log.splitlines(), plan)
        self.assertFalse(report["wal_enabled"])
        self.assertEqual(report["durability_profile"], "WAL_DISABLED_CHECKPOINT_ONLY")
        for kind, engine, wal in (("scored_5b", "wiredtiger", False),
                                 ("calibration", "leanstore", False),
                                 ("calibration", "wiredtiger", 0)):
            with self.assertRaises(ValueError):
                make_plan(engine, "A", kind, 5_000_000_000, 1_000_000_000,
                          base["database"], base["memory"], wal_enabled=wal)
        plan["durability_profile"] = "LOGGED_ASYNC_COMMIT"
        with self.assertRaises(ValueError):
            arguments(plan, "/absolute/synthetic/ycsb")

    def test_explicit_96_client_load_is_validated_and_frozen(self):
        base = candidate("wiredtiger")
        plan = make_plan("wiredtiger", "A", "calibration", base["records"],
                         base["transactions"], base["database"], base["memory"], 96)
        self.assertEqual(plan["load_clients"], 96)
        self.assertIn("loadthreadcount=96", arguments(plan, "/absolute/synthetic/ycsb"))
        old, log = fixture("wiredtiger", "A")
        for before, after in zip(old["expected_config_lines"], plan["expected_config_lines"]):
            log = log.replace(before, after)
        log = log.replace("Load threads: 16", "Load threads: 96")
        self.assertEqual(check_log(log.splitlines(), plan)["log_validation"], "PASS")
        with self.assertRaises(ValueError):
            check_log(log.replace("Load threads: 96", "Load threads: 16").splitlines(), plan)
        for invalid in (True, 20, 0, 96.0):
            with self.assertRaises(ValueError):
                make_plan("wiredtiger", "A", "calibration", base["records"],
                          base["transactions"], base["database"], base["memory"], invalid)

    def test_each_engine_workload_scope_matches_validator(self):
        for engine in ("wiredtiger", "leanstore"):
            for letter in MIX:
                for kind in ("qualification", "calibration", "scored_5b"):
                    with self.subTest(engine=engine, letter=letter, kind=kind):
                        plan = candidate(engine, letter, kind)
                        old, log = fixture(engine, letter, kind)
                        for before, after in zip(old["expected_config_lines"], plan["expected_config_lines"]):
                            log = log.replace(before, after)
                        self.assertEqual(check_log(log.splitlines(), plan)["log_validation"], "PASS")
                        argv = arguments(plan, "/absolute/synthetic/ycsb")
                        self.assertEqual(argv[-3:], ["-s", "-load", "-run"])
                        self.assertEqual(argv.count("-p"), len(plan["properties"]))

    def test_identical_row_shape_and_workloads(self):
        for engine in ("wiredtiger", "leanstore"):
            for letter in MIX:
                p = candidate(engine, letter)["properties"]
                self.assertEqual(p["field_len_dist"], "constant")
                self.assertEqual(p["keyencoding"], "uint64be")
                self.assertEqual(p["insertorder"], "hashed")
                self.assertEqual((p["fieldcount"], p["fieldlength"]), ("1", "120"))
                self.assertEqual(p["writeallfields"], "true")
                self.assertEqual(p["requestdistribution"], "latest" if letter == "D" else "zipfian")
                self.assertEqual((p["minscanlength"], p["maxscanlength"]), ("1", "100"))
                self.assertEqual(p["runthreadcount"], "96")
            f = candidate(engine, "F")["properties"]
            self.assertEqual((f["readproportion"], f["readmodifywriteproportion"],
                              f["updateproportion"]), ("0.5", "0.5", "0"))

    def test_native_memory_is_explicit_not_total_rss(self):
        wt, lean = candidate("wiredtiger"), candidate("leanstore")
        self.assertEqual(wt["properties"]["wiredtiger.cache_size"], str(4321 * 1024**2))
        self.assertEqual(wt["load_clients"], 16)
        self.assertEqual(lean["load_clients"], 96)
        for plan in (wt, lean):
            self.assertEqual(plan["memory_calibration"], "NOT_ESTABLISHED_BY_PLAN")
            self.assertNotIn("target_hwm_gib", plan)
            self.assertNotIn("validation", plan)

    def test_lean_idle_lifecycle_is_explicit_without_weakening_wal(self):
        line = candidate("leanstore")["expected_config_lines"][0]
        for setting in ("idle_slot_maintenance_ms=10", "wal=enabled", "wal_fsync=false",
                        "commit=autonomous", "wal_variant=vector", "direct_io=true"):
            self.assertIn(setting, line)

    def test_wt_explicit_configuration_is_reopen_safe(self):
        config = candidate("wiredtiger")["properties"]["wiredtiger.connection_config"]
        self.assertIn("use_environment=false", config)
        self.assertIn("config_base=false", config)
        self.assertIn("log=(enabled=true", config)
        self.assertIn("mmap=false", config)

    def test_wt_checkpoint_candidate_retains_wal_io_cache_and_dirty_policy(self):
        plan = candidate("wiredtiger")
        config = plan["properties"]["wiredtiger.connection_config"]
        for setting in ("eviction_dirty_target=50", "eviction_dirty_trigger=80",
                        "eviction_updates_target=25", "eviction_updates_trigger=40",
                        "checkpoint=(wait=0)", "transaction_sync=(enabled=false)",
                        "log=(enabled=true,remove=true,file_max=64MB)"):
            self.assertIn(setting, config)
        self.assertEqual(config.count("checkpoint="), 1)
        self.assertNotIn("log_size=", config)
        self.assertNotIn("debug_mode", config)
        self.assertEqual(plan["properties"]["wiredtiger.direct_io"], "[data,log]")
        self.assertEqual(plan["properties"]["wiredtiger.cache_size"], str(4321 * 1024**2))
        self.assertEqual((plan["load_clients"], plan["run_clients"]), (16, 96))

    def test_wt_native_leaf_size_keeps_direct_io_allocation_alignment(self):
        plan = candidate("wiredtiger")
        properties = plan["properties"]
        self.assertEqual(properties["wiredtiger.blk_mgr.btree.leaf_page_max"], "32KB")
        self.assertEqual(properties["wiredtiger.blk_mgr.btree.internal_page_max"], "4KB")
        self.assertEqual(properties["wiredtiger.blk_mgr.allocation_size"], "4KB")
        self.assertIn("leaf_page_max=32KB", plan["expected_config_lines"][1])
        self.assertEqual(properties["wiredtiger.direct_io"], "[data,log]")

    def test_mutated_plan_cannot_create_command(self):
        for engine in ("wiredtiger", "leanstore"):
            for key, value in (("fieldlength", "1"), ("loadthreadcount", "1"),
                               ("keyencoding", "string"), ("readmodifywriteproportion", "1")):
                plan = candidate(engine)
                plan["properties"][key] = value
                with self.assertRaises(ValueError):
                    arguments(plan, "/absolute/ycsb")
            plan = candidate(engine)
            plan["expected_config_lines"][0] += " changed=true"
            with self.assertRaises(ValueError):
                arguments(plan, "/absolute/ycsb")

    def test_reject_malformed_candidates(self):
        for engine in ("wiredtiger", "leanstore"):
            plan = candidate(engine)
            for path in ("relative/db", "/tmp/bad\npath", "/tmp/../bad", "/tmp/null\0"):
                with self.assertRaises(ValueError):
                    make_plan(engine, "A", "calibration", 1_000_000, 100_000, path, plan["memory"])
            for setting in plan["memory"]:
                for invalid in (0, -1, True, 1.5, "3"):
                    memory = dict(plan["memory"], **{setting: invalid})
                    with self.assertRaises(ValueError):
                        make_plan(engine, "A", "calibration", 1_000_000, 100_000, plan["database"], memory)
            with self.assertRaises(ValueError):
                make_plan(engine, "A", "scored_5b", 1_000_000, 100_000, plan["database"], plan["memory"])
        plan = candidate("leanstore")
        with self.assertRaises(ValueError):
            make_plan("leanstore", "A", "calibration", 1_000_000, 100_000,
                      plan["database"], dict(plan["memory"], virtual_gib=1))


if __name__ == "__main__":
    unittest.main()
