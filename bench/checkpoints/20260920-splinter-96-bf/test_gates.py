#!/usr/bin/env python3
"""No-device regression tests for tight Splinter campaign acceptance gates."""
import copy
import unittest

import controller
import validate


class Gates(unittest.TestCase):
    def plan(self):
        return {"order": list("BCDEF"), "operations": {w: validate.OPERATIONS[w] for w in "BCDEF"},
                "records": validate.RECORDS, "cache_mib": 6144, "arena_gib": 1128, "run_clients": 96,
                "binary_sha256": controller.BINARY_SHA, "library_sha256": controller.LIBRARY_SHA,
                "tag": "abcdefgh", "unit": "axiom-ycsb-splinter-96-bf-sweep-5b-20260920-abcdefgh.service",
                "baselines": dict.fromkeys("BCDEF", {}), "initial_predecessor": str(controller.PRIOR_A / "runs/A"),
                "initial_predecessor_unit": "axiom-ycsb-postload-splinter-96-tight-a-5b-20260920-1gqnJn4A.service",
                "initial_predecessor_identity": {"service_pid": "3893989", "service_start_ticks": "33380984",
                    "ycsb_pid": "3894107", "ycsb_start_ticks": "33387459", "wrapper_pid": "3894104"},
                "initial_predecessor_started_utc": "2026-09-20T16:56:48Z",
                "initial_controller_unit": "axiom-ycsb-splinter-96-tight-rerun-5b-20260920-1gqnJn4A.service",
                "initial_controller_pid": "3893967", "initial_predecessor_outcome": "completed"}

    def fixture(self, letter):
        records, ops = validate.RECORDS, validate.OPERATIONS[letter]
        clients, bg = validate.profile(letter)
        counts = {k: int(v * ops) for k, v in validate.MIX[letter].items()}
        blocks = " ".join(f"[{k}: Count={v} Avg=1 99=2]" for k, v in counts.items())
        fixed = ("thread_capacity=128 cache_bytes=6442450944 memtable_bytes=201326592 "
                 "checkpoint_bytes=4563402752 disk_bytes=1211180777472 page_bytes=4096 "
                 "extent_bytes=131072 io_flags=16450 io_qd=256 fanout=8 filter_hash_bits=26 "
                 "use_log=1 queue_scale=100 prefetch_bytes=0 disable_scan_prefetch=1 "
                 "memtable_bg=2 path=/dev/nvme2n1")
        return "\n".join([
            "Load threads: 20", "SplinterDB phase: phase=load clients=20 normal_bg=32 " + fixed,
            f"1000 sec: {records} operations; [INSERT: Count={records} Avg=1]",
            "Load runtime(sec): 1000", f"Load operations(ops): {records}",
            "Load throughput(ops/sec): 5000000", "SplinterDB transition: reopen=true",
            "SplinterDB close(sec): 1", "SplinterDB open(sec): 2",
            f"SplinterDB phase: phase=run clients={clients} normal_bg={bg} " + fixed,
            "Load-to-run transition(sec): 3", f"Run threads: {clients}",
            f"1000 sec: {sum(counts.values())} operations; {blocks}",
            "Run runtime(sec): 1000", f"Run operations(ops): {ops}",
            f"Run throughput(ops/sec): {ops / 1000}", "Run cleanup(sec): 1"])

    def test_all_workloads(self):
        for letter in validate.ORDER:
            with self.subTest(letter=letter):
                report = validate.check_log(self.fixture(letter).splitlines(), letter)
                self.assertEqual(report["validation"], "PASS")
                self.assertEqual(report["metrics"]["End-to-end phases(sec)"], 2004)
                self.assertEqual(report["metrics"]["Run threads"], 96)
                self.assertLessEqual(sum(validate.profile(letter)) + 2 + 2, 128)
                self.assertIsNone(report["data_microcache_bytes"])

    def test_settings_errors_and_phase_fail_closed(self):
        for letter in validate.ORDER:
            good = self.fixture(letter)
            for old, new in (("cache_bytes=6442450944", "cache_bytes=65536"),
                             ("disk_bytes=1211180777472", "disk_bytes=2199023255552"),
                             ("use_log=1", "use_log=0"), ("io_flags=16450", "io_flags=66"),
                             ("Load threads: 20", "Load threads: 16"),
                             ("Run threads: 96", "Run threads: 40"),
                             ("phase=run clients=96", "phase=run clients=40"),
                             ("Run cleanup(sec): 1", "Run cleanup(sec): nan"),
                             ("Load-to-run transition(sec): 3", "Load-to-run transition(sec): 2"),
                             ("reopen=true", "reopen=false"),
                             ("Load operations(ops): 5000000000", "Load operations(ops): 500000000"),
                             ("Load runtime(sec): 1000", "Load runtime(sec): 1001")):
                with self.subTest(letter=letter, mutation=old), self.assertRaises(ValueError):
                    validate.check_log(good.replace(old, new).splitlines(), letter)
            for suffix in ("[READ_FAILED: Count=1 Avg=1]", "[SCAN_FAILED: Count=1 Avg=1]",
                           "[UPDATE_FAILED: Count=1 Avg=1]", "[INSERT_FAILED: Count=1 Avg=1]",
                           "Failed to close SplinterDB instance cleanly", "Out of Space"):
                with self.assertRaises(ValueError):
                    validate.check_log((good + "\n" + suffix).splitlines(), letter)

    def test_f_transactions_not_calls(self):
        text = self.fixture("F")
        report = validate.check_log(text.splitlines(), "F")
        self.assertEqual(report["transactions"], 1_000_000_000)
        self.assertEqual(sum(report["workload_calls"].values()), 1_500_000_000)
        with self.assertRaises(ValueError):
            validate.check_log(text.replace("1500000000 operations;", "1000000000 operations;").splitlines(), "F")

    def test_wal_off_is_explicit_in_both_phases(self):
        logged = self.fixture('A')
        off = logged.replace('use_log=1', 'use_log=0')
        report = validate.check_log(off.splitlines(), 'A', wal_enabled=False)
        self.assertFalse(report['wal_enabled'])
        with self.assertRaises(ValueError):
            validate.check_log(off.splitlines(), 'A')
        with self.assertRaises(ValueError):
            validate.check_log(logged.splitlines(), 'A', wal_enabled=False)
        with self.assertRaises(ValueError):
            validate.check_log(logged.replace('use_log=1', 'use_log=0', 1).splitlines(),
                               'A', wal_enabled=False)

    def test_terminal_identity(self):
        status = {"unit": "test.service", "state": "EXITED", "exit": "0", "validation": "PASS",
                  "permission_restore": "PASS", "service_pid": "1", "service_start_ticks": "2",
                  "ycsb_pid": "3", "ycsb_start_ticks": "4", "wrapper_pid": "5"}
        controller.terminal_fields(status, "test.service")
        for key in status:
            bad = dict(status)
            del bad[key]
            with self.assertRaises(RuntimeError):
                controller.terminal_fields(bad, "test.service")
        for key, value in (("state", "RUNNING"), ("exit", "143"), ("validation", "FAIL"),
                           ("permission_restore", "FAIL"), ("ycsb_pid", "0")):
            with self.assertRaises(RuntimeError):
                controller.terminal_fields(dict(status, **{key: value}), "test.service")

    def test_matched_memory_requires_exact_profiles_in_both_phases(self):
        baseline = self.fixture('A').replace('use_log=1', 'use_log=0')
        candidate = baseline.replace('cache_bytes=6442450944', 'cache_bytes=9932111872').replace(
            'memtable_bytes=201326592', 'memtable_bytes=536870912')
        expected = dict(wal_enabled=False, cache_mib=9472, memtable_mib=512)
        report = validate.check_log(candidate.splitlines(), 'A', **expected)
        self.assertEqual(report['cache_capacity_bytes'], 9472 * 2**20)
        self.assertEqual(report['memtable_capacity_bytes'], 512 * 2**20)
        with self.assertRaises(ValueError):
            validate.check_log(candidate.splitlines(), 'A', wal_enabled=False)
        with self.assertRaises(ValueError):
            validate.check_log(baseline.splitlines(), 'A', **expected)
        for old, new in (('cache_bytes=9932111872', 'cache_bytes=6442450944'),
                         ('memtable_bytes=536870912', 'memtable_bytes=201326592'),
                         ('checkpoint_bytes=4563402752', 'checkpoint_bytes=1')):
            with self.subTest(setting=old), self.assertRaises(ValueError):
                validate.check_log(candidate.replace(old, new, 1).splitlines(), 'A', **expected)
        for key in ('cache_mib', 'memtable_mib', 'checkpoint_mib'):
            for invalid in (0, -1, True, 1.5):
                with self.subTest(key=key, invalid=invalid), self.assertRaises(ValueError):
                    validate.check_log(candidate.splitlines(), 'A', **dict(expected, **{key: invalid}))

    def test_frozen_plan(self):
        plan = self.plan()
        controller.validate_plan(plan)
        for key, value in (("records", 500_000_000), ("cache_mib", 10880), ("arena_gib", 2048),
                           ("run_clients", 40), ("initial_predecessor_outcome", "user_cancelled"),
                           ("stop_request_utc", "2026-09-20T16:51:12Z"),
                           ("binary_sha256", "0" * 64), ("order", list("ABCDEF")), ("tag", "../bad")):
            with self.assertRaises(RuntimeError):
                controller.validate_plan(dict(plan, **{key: value}))
        bad = copy.deepcopy(plan)
        bad["operations"]["E"] = 20_000_000
        with self.assertRaises(RuntimeError):
            controller.validate_plan(bad)

    def test_completed_initial_predecessor(self):
        config = self.plan()
        status = dict(config["initial_predecessor_identity"], unit=config["initial_predecessor_unit"],
                      result_dir=config["initial_predecessor"], state="EXITED", exit="0",
                      permission_restore="PASS", validation="PASS",
                      started_utc=config["initial_predecessor_started_utc"])
        controller.initial_fields(status, config)
        for key, value in (("service_pid", "999"), ("state", "RUNNING"), ("exit", "143"),
                           ("permission_restore", "FAIL"), ("validation", "FAIL"),
                           ("state", "FAILED"), ("started_utc", "2026-09-20T16:43:16Z")):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                controller.initial_fields(dict(status, **{key: value}), config)
        for key in status:
            bad = dict(status)
            del bad[key]
            with self.subTest(missing=key), self.assertRaises(RuntimeError):
                controller.initial_fields(bad, config)

    def test_exact_predecessor_chain(self):
        config = self.plan()
        self.assertEqual(controller.predecessor_for(config, "B"),
                         (controller.PRIOR_A / "runs/A", config["initial_predecessor_unit"], "A"))
        for letter, previous in zip("CDEF", "BCDE"):
            directory, unit, prior_letter = controller.predecessor_for(config, letter)
            self.assertEqual(directory, controller.ROOT / "runs" / previous)
            self.assertEqual(prior_letter, previous)
            self.assertEqual(unit, f"axiom-ycsb-postload-splinter-96-bf-{previous.lower()}-5b-20260920-abcdefgh.service")
        with self.assertRaises(RuntimeError):
            controller.predecessor_for(config, "A")


if __name__ == "__main__":
    unittest.main()
