#!/usr/bin/env python3
"""Read-only acceptance of the two exact queued native builds, not execution.

Pilot/scored launchers must additionally hold the shared benchmark lock and
validate their own fresh scratch, calibrated settings and process lifetimes.
"""
import json
import pathlib
import subprocess

from build_wiredtiger import HARNESS_SHA, WT_ARCHIVE_SHA, check_predecessor, digest, require
from build_leanstore import ARCHIVE_SHA as LEAN_ARCHIVE_SHA

BUILDS = {
    "wiredtiger": {
        "queue": "/home/ubuntu/axiom-wt-build-queue.20260921.Bd8C5oiK",
        "root": "/home/ubuntu/axiom-wt-qualified-build.20260921.WISN9ccI",
        "unit": "axiom-ycsb-wt-build-queue-20260921-bd8c5oik.service",
        "pid": 4121395, "start_ticks": "38490938", "spinlock_type": "pthread_adaptive",
        "scope": "WT_BUILD_AND_BINDING_GATES_ONLY", "archive_sha": WT_ARCHIVE_SHA,
        "required_steps": {"extract-engine", "extract-harness", "extract-python-headers", "configure-engine", "check-engine-locking", "build-engine",
                           "install-engine", "configure-harness", "build-harness", "configure-tests",
                           "build-tests", "call-count-test", "native-runtime-test"},
        "required_artifacts": {"ycsb", "sdk/lib/libwiredtiger.so", "test_wiredtiger_update",
                               "test_wiredtiger_runtime", "engine-CMakeCache.txt", "engine-wiredtiger_config.h"},
    },
    "leanstore": {
        "queue": "/home/ubuntu/axiom-lean-idle-build.20260921.Amk7eyfE",
        "root": "/home/ubuntu/axiom-lean-qualified-build.20260921.IGxx0Ef0",
        "unit": "axiom-ycsb-native-calibration-lean-idle-20260921-amk7eyfe.service",
        "pid": 4138129, "start_ticks": "38787320",
        "service_scope": "system", "status_format": "tracked",
        "runner_sha256": "4d6039c6e94de31ddfbdb4d4c828b17a03728b64553a6d1625fdd521746492ad",
        "scope": "LEANSTORE_BUILD_AND_BINDING_GATES_ONLY", "archive_sha": LEAN_ARCHIVE_SHA,
        "required_steps": {"extract-engine", "extract-harness", "check-safety-patch",
                           "apply-safety-patch", "configure", "compile", "io-gates",
                           "smoke-create", "smoke-recover", "larger-than-pool-create",
                           "larger-than-pool-recover"} | {f"extract-dependency-{i}" for i in range(7)}
                          | {f"extract-source-dependency-{i}" for i in range(2)},
        "required_artifacts": {"ycsb", "test_leanstore_io", "test_leanstore_runtime"},
    },
}


def tracked_build_queue(expected, values):
    """Normalize the new tracked build without accepting an in-flight candidate."""
    require(values.get("state") == "COMPLETE" and values.get("exit") == "0",
            "native build/gates have not completed")
    require(values.get("kind") == "UNSCORED_BUILD_AND_CORRECTNESS"
            and values.get("service_scope") == expected["service_scope"]
            and values.get("unit") == expected["unit"]
            and values.get("service_pid") == str(expected["pid"])
            and values.get("service_start_ticks") == expected["start_ticks"]
            and values.get("result_dir") == expected["queue"]
            and values.get("qualification_result") == expected["root"],
            "tracked native build identity mismatch")
    return {"unit": values["unit"], "pid": int(values["service_pid"]),
            "start_ticks": values["service_start_ticks"],
            "result_root": values["qualification_result"],
            "state": "COMPLETE_BUILD_AND_BINDING_GATES_ONLY"}


def accept_build(engine, queue, unit, pid_present, result):
    expected = BUILDS[engine]
    require(all(queue.get(key) == expected[key] for key in ("unit", "pid", "start_ticks"))
            and queue.get("result_root") == expected["root"], "native queue identity mismatch")
    require(queue.get("state") == "COMPLETE_BUILD_AND_BINDING_GATES_ONLY",
            "native build/gates have not completed")
    require(unit == {"ActiveState": "inactive", "MainPID": "0", "Result": "success"}
            and not pid_present, "native build process has not exited successfully")
    require(result.get("state") == "COMPLETE" and result.get("scope") == expected["scope"],
            "wrong/incomplete native build result")
    require(result.get("engine_archive_sha256") == expected["archive_sha"]
            and result.get("shared_harness_archive_sha256") == HARNESS_SHA,
            "native source/harness provenance mismatch")
    steps = result.get("steps", {})
    require(set(steps) == expected["required_steps"]
            and all(row.get("exit") == 0 for row in steps.values()), "missing/failed native gate")
    if "spinlock_type" in expected:
        require(queue.get("spinlock_type") == expected["spinlock_type"]
                and result.get("spinlock_type") == expected["spinlock_type"]
                and steps["check-engine-locking"].get("spinlock_type") == expected["spinlock_type"],
                "native locking policy mismatch")
    artifacts = result.get("artifacts", {})
    require(expected["required_artifacts"] <= set(artifacts), "missing native artifacts")
    for name, sha in artifacts.items():
        path = pathlib.PurePath(name)
        require(not path.is_absolute() and ".." not in path.parts and path.parts
                and isinstance(sha, str) and len(sha) == 64
                and all(c in "0123456789abcdef" for c in sha), "invalid native artifact manifest")


def check_builds(engine=None):
    """Validate selected qualified engine(s); execution still owns BENCH_LOCK.

    An unrelated engine's preparation is not a correctness prerequisite.
    Callers must independently exclude any still-running build/native test.
    """
    require(engine is None or engine in BUILDS, "unknown native build selection")
    selected = BUILDS if engine is None else {engine: BUILDS[engine]}
    check_predecessor()
    accepted = {}
    for engine, expected in selected.items():
        root, queue_root = pathlib.Path(expected["root"]), pathlib.Path(expected["queue"])
        tracked = expected.get("status_format") == "tracked"
        if tracked:
            values = dict(line.split("=", 1) for line in
                          (queue_root / "tracked-service.status").read_text().splitlines())
            queue = tracked_build_queue(expected, values)
        else:
            queue = json.loads((queue_root / "queue-status.json").read_text())
        manager = ["systemctl"] + ([] if expected.get("service_scope") == "system" else ["--user"])
        text = subprocess.check_output(manager + ["show", expected["unit"],
            "-p", "ActiveState", "-p", "MainPID", "-p", "Result"], text=True)
        unit = dict(line.split("=", 1) for line in text.splitlines())
        # Reject still-waiting queues before trying to read nonexistent outputs.
        require(queue.get("state") == "COMPLETE_BUILD_AND_BINDING_GATES_ONLY",
                engine + " build/gates are not complete")
        result = json.loads((root / "result.json").read_text())
        accept_build(engine, queue, unit, pathlib.Path("/proc", str(expected["pid"])).exists(), result)
        if tracked:
            require(digest(queue_root / "run.py") == expected["runner_sha256"],
                    "tracked build runner changed")
            frozen = json.loads((queue_root / "frozen-inputs.json").read_text())
            require(frozen and all((queue_root / name).resolve().is_relative_to(queue_root)
                                   and digest(queue_root / name) == sha for name, sha in frozen.items()),
                    "tracked build inputs changed")
        else:
            subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"],
                           cwd=queue_root, check=True)
        for name, sha in result["artifacts"].items():
            require((root / name).resolve().is_relative_to(root), "native artifact escapes result root")
            require(digest(root / name) == sha, "native artifact changed: " + name)
        inputs = json.loads((root / "input-hashes.json").read_text())
        require(inputs and all((root / name).resolve().is_relative_to(root)
                               and digest(root / name) == sha for name, sha in inputs.items()),
                "native build inputs changed")
        accepted[engine] = {"root": str(root), "result_sha256": digest(root / "result.json"),
                            "artifacts": result["artifacts"], "scope": result["scope"]}
        if "spinlock_type" in expected:
            accepted[engine]["spinlock_type"] = expected["spinlock_type"]
    return accepted
