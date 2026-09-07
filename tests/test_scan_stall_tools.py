#!/usr/bin/env python3
"""Synthetic clock/population checks; no database, fio, or disk writes."""
import contextlib
import io
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "bench"))
from analyze_scan_stall import report


class DiagnosticToolsTest(unittest.TestCase):
    def test_metadata_probe_reads_the_complete_sst_set_once(self):
        script = Path(__file__).resolve().parents[1] / "bench/probe_metadata_under_reads.sh"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            db = root / "db"
            db.mkdir()
            expected = {f"sst-{i:08d}.sst" for i in range(2400)}
            for name in expected:
                (db / name).touch()
            (db / "bucket-1.rmeta").touch()
            output = subprocess.check_output(
                ["env", "PROBE_DRY_RUN=1", "PROBE_BURST_MB=2048",
                 "bash", str(script), str(db), str(root / "out")], text=True)
            seen = []
            jobs = 0
            for line in output.splitlines():
                if line.startswith("read_job "):
                    _, job, names = line.split()
                    self.assertEqual(int(job), jobs)
                    jobs += 1
                    self.assertLess(len(names), 4096)
                    seen.extend(names.split(":"))
            self.assertEqual(jobs, 96)
            self.assertEqual(len(seen), len(expected))
            self.assertEqual(set(seen), expected)
            self.assertIn("burst_bytes_per_case 2147483648", output)
            self.assertFalse((root / "out").exists())

    def test_write_geometry_is_disjoint_and_exact(self):
        script = Path(__file__).resolve().parents[1] / "bench/fresh_data_read_probe.sh"
        for gib, writers in ((64, 24), (1, 3), (1, 256)):
            output = subprocess.check_output(
                ["env", "DRY_RUN=1", f"BURST_GB={gib}", f"WRITERS={writers}",
                 "bash", str(script)], text=True)
            end = 0
            lines = output.splitlines()
            self.assertEqual(len(lines), writers)
            for line in lines:
                _, offset, size = map(int, line.split())
                self.assertEqual(offset, end)
                self.assertGreater(size, 0)
                self.assertEqual(offset % 65536, 0)
                self.assertEqual(size % 65536, 0)
                end = offset + size
            self.assertEqual(end, gib * 1024**3)

    def test_absolute_clock_join_and_request_weighted_latency(self):
        # The unrelated device interval at 00:00:00 MUST NOT join the scan
        # interval at 00:01:30. Device request means weight 9:1, not 1:1.
        keys = ["unix_us", "scans", "runs", "pages", "decoded", "waves",
                "scan_io_ops", "scan_io_ns", "tiers"]
        rows = ["\t".join(keys),
                "1577836890000000\t0\t0\t0\t0\t0\t0\t0\t0,1",
                "1577836900000000\t100\t200\t300\t250\t150\t150\t30000000\t0,1"]
        files = {
            "routing-samples.tsv.scans.tsv": "\n".join(rows) + "\n",
            "run.log": (
                "2020-01-01 00:01:30 0 sec: 0 operations; [INSERT: Count=0]\n"
                "2020-01-01 00:01:40 10 sec: 100 operations; [SCAN: Count=100]\n"),
            "iostat.log": (
                "2020-01-01T00:00:00+0000\n"
                "Device r/s rMB/s wMB/s r_await rareq-sz\n"
                "nvme1n1 1000 1000 1000 999 999\n"
                "2020-01-01T00:01:31+0000\n"
                "nvme1n1 900 9 2 1 4\n"
                "2020-01-01T00:01:32+0000\n"
                "nvme1n1 100 1 4 9 8\n"),
        }
        output = io.StringIO()
        with patch.object(Path, "open", lambda path: io.StringIO(files[path.name])):
            with contextlib.redirect_stdout(output):
                report(Path("unused"), "nvme1n1")
        data = output.getvalue().splitlines()[1].split()
        self.assertEqual(float(data[1]), 10)       # transactions/s
        self.assertEqual(float(data[7]), 200)      # microseconds/wave
        self.assertEqual(float(data[8]), 5)        # mean device read rate
        self.assertEqual(float(data[10]), 1.8)     # weighted await, NOT 5
        self.assertEqual(float(data[11]), 4.4)     # weighted request size


if __name__ == "__main__":
    unittest.main()
