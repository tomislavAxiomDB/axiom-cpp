#!/usr/bin/env python3
"""Explicit fresh-only LeanStore measurement; never implies recovery passed."""
import fcntl
import json
import os
import pathlib
import subprocess
import sys

from build_wiredtiger import BENCH_LOCK, digest, require
from run_native_pilot import (check_service, execute, pilot_plan, stamp, status,
                              ticks)

PROFILE = "FRESH_DATABASE_ONLY_RECOVERY_FAILED"


def fresh_packet(evidence, root):
    require(evidence.get("profile") == PROFILE and evidence.get("recovery_validation") == "FAILED",
            "fresh-only profile must disclose failed recovery")
    require(evidence.get("fresh_create_records") == 12000000
            and evidence.get("fresh_create_validation") == "PASS"
            and evidence.get("native_io_validation") == "PASS",
            "missing completed fresh-database checks")
    for name, sha in evidence["files"].items():
        path = pathlib.Path(name)
        require(path.is_absolute() and digest(path) == sha, "fresh-database evidence changed")
    require(digest(root / "ycsb") == evidence["binary_sha256"], "native binary changed")
    inputs = json.loads((root / "input-hashes.json").read_text())
    require(inputs and all((root / name).resolve().is_relative_to(root)
                           and digest(root / name) == sha for name, sha in inputs.items()),
            "frozen native build inputs changed")
    require("PASS: create records=12000000" in pathlib.Path(evidence["create_log"]).read_text(),
            "missing every-record fresh-database pass")
    require("Exit status: 0" in pathlib.Path(evidence["create_resources"]).read_text(),
            "fresh create did not exit successfully")
    require(not pathlib.Path("/proc", str(evidence["prior_service_pid"])).exists()
            and not pathlib.Path("/proc", str(evidence["prior_native_pid"])).exists(),
            "previous native test has not exited")
    unit = dict(line.split("=", 1) for line in subprocess.check_output(
        ["systemctl", "show", evidence["prior_unit"], "-p", "ActiveState", "-p", "MainPID"],
        text=True).splitlines())
    require(unit == {"ActiveState": "inactive", "MainPID": "0"}, "previous test still active")
    return {"root": str(root), "scope": PROFILE,
            "artifacts": {"ycsb": evidence["binary_sha256"]}}


def main():
    root = pathlib.Path(__file__).resolve().parent
    require(len(sys.argv) == 2 and sys.argv[1] == "--execute", "explicit execution required")
    require(root.parent == pathlib.Path("/home/ubuntu") and
            root.name.startswith("axiom-native-calibration."), "use frozen persistent pilot root")
    require(not (root / "tracked-service.status").exists(), "already attempted; no automatic retry")
    subprocess.run(["sha256sum", "--check", "--quiet", "input.sha256"], cwd=root, check=True)
    spec = json.loads((root / "pilot.json").read_text())
    require(spec.get("qualification_profile") == PROFILE and spec.get("engine") == "leanstore"
            and spec.get("wal_enabled") is True, "invalid fresh-only measurement profile")
    plan = pilot_plan(spec)
    check_service(spec["unit"], spec["service_scope"])
    evidence_path = pathlib.Path(spec["fresh_evidence"])
    require(digest(evidence_path) == spec["prerequisite_results"]["leanstore"],
            "fresh-database evidence manifest changed")
    with BENCH_LOCK.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        packet = fresh_packet(json.loads(evidence_path.read_text()), evidence_path.parent)
        status(root, state="RUNNING", kind="calibration", qualification_profile=PROFILE,
               recovery_validation="FAILED", unit=spec["unit"], service_scope=spec["service_scope"],
               result_dir=root, started_utc=stamp(), service_pid=os.getpid(),
               service_start_ticks=ticks(os.getpid()), engine="leanstore",
               records=plan["records"], operations=plan["transactions"], phases="load run")
        try:
            execute(root, spec, plan, {"leanstore": packet}, lock)
        except BaseException as error:
            status(root, state="FAILED", validation="FAIL", error=repr(error), finished_utc=stamp())
            raise


if __name__ == "__main__":
    main()
