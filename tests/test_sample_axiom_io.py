#!/usr/bin/env python3
"""Counter math and process binding parsing; no benchmark or device writes."""
import importlib.util
import contextlib
import datetime as dt
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    "sample_axiom_io", Path(__file__).resolve().parents[1] / "bench/sample_axiom_io.py")
sampler = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sampler)


class CounterTests(unittest.TestCase):
    def test_comm_and_stat_field_positions(self):
        tail = ["R"] + [str(field) for field in range(4, 53)]
        self.assertEqual(sampler.process_counters("123 (a strange ) name) " + " ".join(tail)),
                         (22, 14, 15))

    def test_rates_use_actual_interval_and_fixed_sector_units(self):
        before = {"disk": [0] * 17, "user": 20, "system": 10}
        after = {"disk": [100, 0, 1024, 70, 40, 0, 2048, 50, 7, 200, 500] + [0] * 6,
                 "user": 45, "system": 60}
        rates = sampler.interval_rates(before, after, 250_000_000, 100)
        self.assertEqual(rates["read_MiB_s"], 2)
        self.assertEqual(rates["write_MiB_s"], 4)
        self.assertEqual(rates["read_iops"], 400)
        self.assertEqual(rates["queue_depth"], 2)
        self.assertEqual(rates["util_percent"], 80)
        self.assertEqual(rates["cpu_cores"], 3)
        rates = sampler.interval_rates(before, after, 500_000_000, 100)
        self.assertEqual(rates["read_MiB_s"], 1)

    def test_counter_reset_is_not_idle(self):
        before = {"disk": [10] * 17, "user": 20, "system": 10}
        after = {"disk": [0] * 17, "user": 30, "system": 20}
        self.assertIsNone(sampler.interval_rates(before, after, 100_000_000, 100))

    def test_inflight_gauge_may_decrease(self):
        before = {"disk": [10] * 17, "user": 20, "system": 10}
        after = {"disk": [10] * 17, "user": 20, "system": 10}
        after["disk"][8] = 0
        self.assertIsNotNone(sampler.interval_rates(before, after, 100_000_000, 100))

    def test_subsecond_join_duration_gaps_and_phase_overlap(self):
        analyzer_spec = importlib.util.spec_from_file_location(
            "analyze_axiom_profile", Path(__file__).resolve().parents[1] / "bench/analyze_axiom_profile.py")
        analyzer = importlib.util.module_from_spec(analyzer_spec)
        analyzer_spec.loader.exec_module(analyzer)
        epoch = int(dt.datetime(2026, 9, 9, tzinfo=dt.timezone.utc).timestamp())
        with tempfile.TemporaryDirectory() as directory:
            run = Path(directory)
            profile = run / "profile"
            profile.mkdir()
            (run / "tracked-service.status").write_text(f"profile_dir={profile}\nycsb_pid=123\n")
            (profile / "profile.meta").write_text("started_unix_ns=0\n")
            (profile / "pidstat.tsv").write_text("")
            (run / "iostat.log").write_text("")
            (run / "run.log").write_text(
                "2026-09-09 00:00:00 0 sec: 0 operations;\n"
                f"[axiom-phase] begin_unix_us={epoch * 1000000 + 1100000} end_unix_us={epoch * 1000000 + 1100000} phase=trl.rela.begin subject=level-4\n"
                f"[axiom-phase] begin_unix_us={epoch * 1000000 + 1100000} end_unix_us={epoch * 1000000 + 1600000} phase=trl.rela.complete subject=level-4\n"
                "Load runtime(sec): 3\n")
            sample_rows = ["unix_ns\tinterval_ms\tsample_valid\tread_MiB_s\twrite_MiB_s\tqueue_depth\tutil_percent\tuser_cores\tsystem_cores\tcpu_cores"]
            for offset, valid in ((1250, 1), (1500, 1), (1750, 0), (2000, 1)):
                sample_rows.append(f"{epoch * 1000000000 + offset * 1000000}\t250\t{valid}\t0\t0\t0\t0\t1\t0\t1")
            (profile / "io-cpu-subsecond.tsv").write_text("\n".join(sample_rows) + "\n")
            output = io.StringIO()
            with patch.object(sys, "argv", ["analyzer", str(run), "--subsecond"]), contextlib.redirect_stdout(output):
                analyzer.main()
            text = output.getvalue()
            self.assertIn("mean interval 0.250 s", text)
            self.assertIn("near_idle: 3 samples, 0.750/0.750 seconds", text)
            self.assertIn("load 1.000..1.500s: 2 samples", text)
            self.assertIn("load 1.750..2.000s: 1 samples", text)
            self.assertIn("width_rewrites=level-4", text)


if __name__ == "__main__":
    unittest.main()
