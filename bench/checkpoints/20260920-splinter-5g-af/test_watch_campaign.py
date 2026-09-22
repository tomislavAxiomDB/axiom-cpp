#!/usr/bin/env python3
"""Synthetic comparison tests; no database or measured-run modifications."""
import unittest

from watch_campaign import compare_window, reference_beats


class MatchedWindowTests(unittest.TestCase):
    def setUp(self):
        self.lines = [
            "Load threads: 20",
            "2026-09-20 00:00:00 0 sec: 0 operations; [INSERT: Count=0]",
            "2026-09-20 00:01:10 70 sec: 5000 operations; [INSERT: Count=5000]",
            "Run threads: 96",
            "2026-09-20 00:02:00 0 sec: 0 operations; [READ: Count=0] [UPDATE: Count=0]",
            "2026-09-20 00:02:10 10 sec: 150 operations; [READ: Count=100] [UPDATE: Count=50]",
            "2026-09-20 00:03:10 70 sec: 1500 operations; [READ: Count=1000] [UPDATE: Count=500]",
        ]
        self.progress = dict(seconds=70, operations=700, recent_seconds=60, recent_ops_s=10)

    def test_load_and_workload_elapsed_are_separate(self):
        load = reference_beats(self.lines, "B", "LOAD")
        run = reference_beats(self.lines, "B", "WORKLOAD")
        self.assertEqual(load[70]["operations"], 5000)
        self.assertEqual(run[70]["operations"], 1500)

    def test_f_uses_read_transactions_not_total_calls(self):
        beats = reference_beats(self.lines, "F", "WORKLOAD")
        self.assertEqual(beats[70]["operations"], 1000)
        result = compare_window(self.progress, beats, 100)
        self.assertEqual(result["kind"], "MATCHED_ELAPSED")
        self.assertAlmostEqual(result["candidate_change_pct"], -30)
        self.assertEqual(result["recent_ops_s"], 15)
        self.assertAlmostEqual(result["candidate_recent_change_pct"], -100 / 3)

    def test_no_interpolation_for_missing_elapsed(self):
        beats = reference_beats(self.lines, "F", "WORKLOAD")
        result = compare_window(dict(self.progress, seconds=65), beats, 100)
        self.assertEqual(result["kind"], "NO_EXACT_WINDOW")
        self.assertNotIn("candidate_change_pct", result)

    def test_completed_baseline_is_not_a_matched_window(self):
        beats = reference_beats(self.lines, "F", "WORKLOAD")
        result = compare_window(dict(self.progress, seconds=80), beats, 100)
        self.assertEqual(result, {"kind": "BASELINE_FINISHED", "final_phase_ops_s": 100})

    def test_missing_recent_start_does_not_invent_a_recent_rate(self):
        beats = reference_beats(self.lines, "F", "WORKLOAD")
        del beats[10]
        result = compare_window(self.progress, beats, 100)
        self.assertEqual(result["kind"], "MATCHED_ELAPSED")
        self.assertNotIn("recent_ops_s", result)

    def test_zero_and_missing_beats_are_not_divided(self):
        beats = reference_beats(self.lines, "F", "WORKLOAD")
        result = compare_window(dict(self.progress, seconds=0), beats, 100)
        self.assertEqual(result["kind"], "NO_EXACT_WINDOW")
        self.assertEqual(compare_window(self.progress, {}, 100)["kind"], "NO_EXACT_WINDOW")


if __name__ == "__main__":
    unittest.main()
