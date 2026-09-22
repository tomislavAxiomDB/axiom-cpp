#!/usr/bin/env python3
"""Synthetic prerequisite acceptance tests; never contacts live queues."""
import copy
import unittest

from native_ready import BUILDS, HARNESS_SHA, accept_build, tracked_build_queue


def fixture(engine):
    expected = BUILDS[engine]
    queue = {key: expected[key] for key in ("unit", "pid", "start_ticks")}
    queue.update(result_root=expected["root"], state="COMPLETE_BUILD_AND_BINDING_GATES_ONLY")
    unit = {"ActiveState": "inactive", "MainPID": "0", "Result": "success"}
    result = {"state": "COMPLETE", "scope": expected["scope"],
              "engine_archive_sha256": expected["archive_sha"],
              "shared_harness_archive_sha256": HARNESS_SHA,
              "steps": {step: {"exit": 0} for step in expected["required_steps"]},
              "artifacts": {name: "a" * 64 for name in expected["required_artifacts"]}}
    if "spinlock_type" in expected:
        queue["spinlock_type"] = result["spinlock_type"] = expected["spinlock_type"]
        result["steps"]["check-engine-locking"]["spinlock_type"] = expected["spinlock_type"]
    return queue, unit, False, result


class ReadyGates(unittest.TestCase):
    def test_tracked_build_requires_exact_completed_identity(self):
        expected = BUILDS["leanstore"]
        values = dict(state="COMPLETE", exit="0", kind="UNSCORED_BUILD_AND_CORRECTNESS",
                      service_scope="system", unit=expected["unit"], service_pid=str(expected["pid"]),
                      service_start_ticks=expected["start_ticks"], result_dir=expected["queue"],
                      qualification_result=expected["root"])
        self.assertEqual(tracked_build_queue(expected, values), fixture("leanstore")[0])
        for key in values:
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                tracked_build_queue(expected, dict(values, **{key: "wrong"}))
        for state in ("RUNNING", "FAILED", "DEADLINE_REACHED"):
            with self.assertRaisesRegex(RuntimeError, "not completed"):
                tracked_build_queue(expected, dict(values, state=state))

    def test_adaptive_locking_selection_required(self):
        for target in ("queue", "result", "step"):
            for value in (None, "pthread", "gcc"):
                queue, unit, present, result = fixture("wiredtiger")
                changed = {"queue": queue, "result": result,
                           "step": result["steps"]["check-engine-locking"]}[target]
                changed["spinlock_type"] = value
                with self.subTest(target=target, value=value), self.assertRaisesRegex(
                        RuntimeError, "locking policy mismatch"):
                    accept_build("wiredtiger", queue, unit, present, result)

    def test_complete_exact_builds(self):
        for engine in BUILDS:
            accept_build(engine, *fixture(engine))

    def test_waiting_failed_replaced_queue_rejected(self):
        for engine in BUILDS:
            for key, value in (("state", "WAITING_FOR_SPLINTER_5G_COMPLETION"),
                               ("state", "FAILED"), ("pid", 99), ("start_ticks", "9"),
                               ("unit", "wrong.service"), ("result_root", "/wrong/root")):
                queue, unit, present, result = fixture(engine)
                queue[key] = value
                with self.assertRaises(RuntimeError):
                    accept_build(engine, queue, unit, present, result)

    def test_processes_must_exit_successfully(self):
        for engine in BUILDS:
            queue, unit, _, result = fixture(engine)
            with self.assertRaises(RuntimeError):
                accept_build(engine, queue, unit, True, result)
            for key, value in (("ActiveState", "active"), ("MainPID", "9"), ("Result", "exit-code")):
                with self.assertRaises(RuntimeError):
                    accept_build(engine, queue, dict(unit, **{key: value}), False, result)

    def test_missing_failed_native_steps_rejected(self):
        for engine in BUILDS:
            queue, unit, present, result = fixture(engine)
            for step in BUILDS[engine]["required_steps"]:
                for omit in (False, True):
                    changed = copy.deepcopy(result)
                    if omit:
                        del changed["steps"][step]
                    else:
                        changed["steps"][step]["exit"] = 1
                    with self.assertRaises(RuntimeError):
                        accept_build(engine, queue, unit, present, changed)

    def test_wrong_provenance_or_artifacts_rejected(self):
        for engine in BUILDS:
            queue, unit, present, result = fixture(engine)
            for key in ("state", "scope", "engine_archive_sha256", "shared_harness_archive_sha256"):
                with self.assertRaises(RuntimeError):
                    accept_build(engine, queue, unit, present, dict(result, **{key: "wrong"}))
            for artifacts in ({}, {"ycsb": "a" * 64},
                              dict(result["artifacts"], ycsb="bad-hash"),
                              dict(result["artifacts"], **{"../escaped": "a" * 64}),
                              dict(result["artifacts"], **{"/absolute": "a" * 64})):
                with self.assertRaises(RuntimeError):
                    accept_build(engine, queue, unit, present, dict(result, artifacts=artifacts))


if __name__ == "__main__":
    unittest.main()
