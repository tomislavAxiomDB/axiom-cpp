#!/usr/bin/env python3
"""Parser guards for the read-only fold-policy comparison."""
import pathlib
import tempfile
import unittest

from compare_fold_policy import FINAL_PREFIXES, cache_contract, fields, operation_count, read_log


class ComparisonParsing(unittest.TestCase):
    def test_elastic_cache_is_explicit_and_bounded(self):
        fixed = {"cache_capacity_bytes": 65536}
        self.assertEqual(cache_contract(fixed)["mode"], "fixed")
        summary = dict(cache_capacity_bytes=1126400, cache_obligatory_floor_bytes=65536,
                       cache_share_pipeline=True)
        shared = dict(validation="PASS", obligatory_floor_bytes=65536,
                      terminal_cache_bytes=0, charged_peak_loan_bytes=1060864,
                      pipeline_limit_bytes=637534208, foreground={"elastic_bytes": "1060864"})
        with self.assertRaisesRegex(ValueError, "explicit comparison opt-in"):
            cache_contract(summary, shared)
        self.assertEqual(cache_contract(summary, shared, allow_elastic=True)["mode"],
                         "pipeline-sharing")
        for bad in (dict(shared, validation="FAIL"), dict(shared, terminal_cache_bytes=1060864),
                    dict(shared, pipeline_limit_bytes=1), dict(shared, charged_peak_loan_bytes=0)):
            with self.assertRaises(ValueError):
                cache_contract(summary, bad, allow_elastic=True)
        with self.assertRaises(ValueError):
            cache_contract(dict(summary, cache_capacity_bytes=65536), shared, allow_elastic=True)

    def test_authorized_transaction_counts(self):
        self.assertEqual(operation_count("M1"), 1_000_000_000)
        self.assertEqual({key: operation_count(key) for key in "ABCDEF"},
                         dict(A=1_000_000_000, B=1_000_000_000,
                              C=500_000_000, D=1_000_000_000,
                              E=200_000_000, F=1_000_000_000))
        with self.assertRaisesRegex(ValueError, "unsupported workload"):
            operation_count("G")

    def parse(self, body, initial_run_operations=0):
        fixture = (
            "2026-09-19 00:00:00 0 sec: 0 operations;\n"
            "Run threads: 96\n"
            f"2026-09-19 00:01:00 0 sec: {initial_run_operations} operations;\n" + body +
            "\n".join(prefix + "example=0" for prefix in FINAL_PREFIXES) + "\n")
        with tempfile.TemporaryDirectory(prefix="axiom-fold-parser-") as temporary:
            path = pathlib.Path(temporary) / "run.log"
            path.write_text(fixture)
            return read_log(path)

    def test_numeric_and_hyphenated_fields(self):
        self.assertEqual(fields("total-route-peak-bytes=12 bpe=7.5 cost=2e3 flag=off"),
                         {"total-route-peak-bytes": 12, "bpe": 7.5,
                          "cost": 2000.0, "flag": "off"})

    def test_zero_second_heartbeat_can_have_completed_calls(self):
        starts, _, _, _, _ = self.parse("", initial_run_operations=95)
        self.assertEqual(starts["run"] - starts["load"], 60)

    def test_physical_id_reuse_does_not_reuse_plan(self):
        body = """[tiering] alloc-out bucket-12
[tiering] cooperative-plan out=bucket-12 input-work-bytes=123
[axiom-phase] begin_unix_us=100 end_unix_us=101 phase=merge.producers.begin subject=bucket-12
[axiom-phase] begin_unix_us=200 end_unix_us=201 phase=merge-retire-delete subject=bucket-12
[tiering] alloc-out bucket-12
[axiom-phase] begin_unix_us=300 end_unix_us=301 phase=merge.producers.begin subject=bucket-12
[axiom-phase] begin_unix_us=400 end_unix_us=401 phase=merge-retire-delete subject=bucket-12
"""
        _, _, jobs, _, _ = self.parse(body)
        self.assertEqual(len(jobs), 2)
        self.assertEqual(jobs[0]["whole_job_planned_input_bytes"], 123)
        self.assertIsNone(jobs[1]["whole_job_planned_input_bytes"])
        self.assertLess(jobs[0]["retire_end"], jobs[1]["begin"])

    def test_incomplete_memory_profile_is_not_a_pass(self):
        _, _, _, _, bounds = self.parse(
            "total-route-peak-bytes=12 transient-limit-bytes=20\n"
            "memory-peak-bytes=11 memory-limit-bytes=10\n"
            "total-route-peak-bytes=[interleaved] transient-limit-bytes=20\n")
        self.assertEqual(bounds["complete_profile_checks"], 2)
        self.assertEqual(bounds["incomplete_profile_lines"], 1)
        self.assertEqual(len(bounds["violations"]), 1)
        self.assertEqual(bounds["violations"][0]["kind"], "memory-peak-bytes")

    def test_cleanup_claims_are_separate(self):
        _, _, _, counts, _ = self.parse(
            "[scan-fold-policy] source-tier=1\n"
            "[tiering] preterminal-fold-claim stable-value=1 optional=0\n"
            "Run runtime(sec): 10\n"
            "[tiering] idle-fold tier=1\n")
        self.assertEqual(counts["run"]["optional_scan_claims"], 1)
        self.assertEqual(counts["run"]["stable_young_generation_claims"], 1)
        self.assertNotIn("idle_folds", counts["run"])
        self.assertEqual(counts["cleanup"]["idle_folds"], 1)

    def test_duplicate_final_tag_is_refused(self):
        with self.assertRaisesRegex(ValueError, "duplicate final tag"):
            self.parse(FINAL_PREFIXES[0] + "scans=0\n")

    def test_upper_and_l0_resident_claims(self):
        _, _, _, counts, _ = self.parse(
            "[tiering] upper-resident-fold-claim source-tier=0 stable-value=0 optional=1\n"
            "[tiering] upper-resident-fold-claim source-tier=1 stable-value=1 optional=1\n")
        self.assertEqual(counts["run"]["upper_resident_claims"], 2)
        self.assertEqual(counts["run"]["stable_young_generation_claims"], 1)
        self.assertNotIn("preterminal_claims", counts["run"])


if __name__ == "__main__":
    unittest.main()
