#!/usr/bin/env python3
"""No-device checks for the post-F cache experiment's detached launch gate."""
import copy
import unittest

import queue_sweep as queue


class QueueGates(unittest.TestCase):
    def plan(self):
        return {"queue_root": "/home/ubuntu/axiom-splinter-5g-queue.20260920.abcdefgh",
                "queue_unit": "axiom-ycsb-splinter-5g-queue-20260920-abcdefgh.service",
                "campaign_root": "/home/ubuntu/axiom-splinter-5g-af-5b.20260920.ijklmnop",
                "campaign_unit": "axiom-ycsb-splinter-5g-af-sweep-5b-20260920-ijklmnop.service",
                "predecessor_root": str(queue.PRIOR_BF), "predecessor_unit": queue.PRIOR_UNIT,
                "predecessor_pid": queue.PRIOR_PID, "predecessor_ticks": "12345678",
                "cache_mib": 5120, "order": list("ABCDEF")}

    def state(self, phase, letters):
        return {"state": phase, "controller_pid": int(queue.PRIOR_PID),
                "completed": {w: {"validation": "PASS"} for w in letters}}

    def test_active_campaign_never_launches(self):
        for phase in ("RUNNING", "BETWEEN_RUNS", "LAUNCHING", "COMPLETE"):
            with self.subTest(phase=phase):
                self.assertFalse(queue.readiness(self.plan(), self.state(phase, "BCDEF"),
                    {"MainPID": queue.PRIOR_PID, "ActiveState": "active"}, "12345678"))

    def test_only_complete_inactive_campaign_is_ready(self):
        state = self.state("COMPLETE", "BCDEF")
        self.assertTrue(queue.readiness(self.plan(), state,
            {"MainPID": "0", "ActiveState": "inactive"}, None))
        for phase in ("RUNNING", "BETWEEN_RUNS", "HALTED", "STOPPED_AFTER_CURRENT", "FAILED"):
            with self.subTest(phase=phase), self.assertRaises(RuntimeError):
                queue.readiness(self.plan(), self.state(phase, "BCDEF"),
                    {"MainPID": "0", "ActiveState": "inactive"}, None)

    def test_missing_failed_or_wrong_predecessor(self):
        good = self.state("COMPLETE", "BCDEF")
        for mutation in (dict(good, controller_pid=999), self.state("COMPLETE", "BCDE"),
                         self.state("COMPLETE", "ABCDEF")):
            with self.assertRaises(RuntimeError):
                queue.readiness(self.plan(), mutation,
                    {"MainPID": "0", "ActiveState": "inactive"}, None)
        bad = copy.deepcopy(good)
        bad["completed"]["F"]["validation"] = "FAIL"
        with self.assertRaises(RuntimeError):
            queue.readiness(self.plan(), bad, {"MainPID": "0", "ActiveState": "inactive"}, None)

    def test_exit_transition_is_wait_not_early_launch(self):
        for pid, ticks in ((queue.PRIOR_PID, "12345678"), (queue.PRIOR_PID, None), ("0", None)):
            self.assertFalse(queue.readiness(self.plan(), self.state("COMPLETE", "BCDEF"),
                {"MainPID": pid, "ActiveState": "deactivating"}, ticks))

    def test_pid_reuse_and_failed_service_rejected(self):
        for system, ticks in (({"MainPID": queue.PRIOR_PID, "ActiveState": "active"}, "87654321"),
                              ({"MainPID": "99", "ActiveState": "active"}, "12345678"),
                              ({"MainPID": "0", "ActiveState": "failed"}, None),
                              ({"MainPID": "0", "ActiveState": "inactive"}, "12345678")):
            with self.assertRaises(RuntimeError):
                queue.readiness(self.plan(), self.state("COMPLETE", "BCDEF"), system, ticks)

    def test_frozen_queue_plan(self):
        good = self.plan()
        queue.validate_plan(good)
        for key, value in (("cache_mib", 6144), ("order", list("BCDEF")),
                           ("predecessor_pid", "3893967"), ("predecessor_ticks", "0"),
                           ("predecessor_unit", "legacy.service"), ("queue_unit", "other.service"),
                           ("campaign_unit", "other.service"),
                           ("campaign_root", "/mnt/nvme1/axiom-splinter-5g-af-5b.20260920.ijklmnop")):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                queue.validate_plan(dict(good, **{key: value}))


if __name__ == "__main__":
    unittest.main()
