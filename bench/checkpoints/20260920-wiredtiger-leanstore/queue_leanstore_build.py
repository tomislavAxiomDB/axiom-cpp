#!/usr/bin/env python3
"""Serialize native LeanStore gates after Splinter and the queued WT build."""
import argparse
import json
import os
import pathlib
import subprocess
import sys
import time

from build_wiredtiger import check_predecessor, require

WT_QUEUE = pathlib.Path("/home/ubuntu/axiom-wt-build-queue.20260921.CBFoIBVK")
WT_UNIT = "axiom-ycsb-wt-build-queue-20260921-cbfoibvk.service"
WT_PID = 4086702
WT_TICKS = "37787329"


def now():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def predecessor_ready(previous, unit, pid_present):
    require(previous.get("unit") == WT_UNIT and previous.get("pid") == WT_PID and
            previous.get("start_ticks") == WT_TICKS, "WT queue identity changed")
    require(previous.get("state") != "FAILED", "WT prerequisite failed; inspect before continuing")
    return (previous.get("state") == "COMPLETE_BUILD_AND_BINDING_GATES_ONLY" and
            unit == {"ActiveState": "inactive", "MainPID": "0"} and not pid_present)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("queue_root", type=pathlib.Path)
    root = parser.parse_args().queue_root.resolve()
    require(root.parent == pathlib.Path("/home/ubuntu"), "queue must be persistent")
    plan = json.loads((root / "queue.json").read_text())
    subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"], cwd=root, check=True)
    identity = {"pid": os.getpid(), "unit": plan["unit"], "started_utc": now(),
        "start_ticks": pathlib.Path("/proc/self/stat").read_text().split(") ", 1)[1].split()[19],
        "result_root": plan["result_root"], "predecessor_queue": str(WT_QUEUE)}

    def status(state, **extra):
        row = dict(identity, state=state, updated_utc=now(), **extra)
        temporary = root / "queue-status.json.tmp"
        temporary.write_text(json.dumps(row, indent=2) + "\n")
        temporary.replace(root / "queue-status.json")
        print(json.dumps(row), flush=True)

    try:
        while True:
            previous = json.loads((WT_QUEUE / "queue-status.json").read_text())
            unit = None
            if previous.get("state") == "COMPLETE_BUILD_AND_BINDING_GATES_ONLY":
                text = subprocess.check_output(["systemctl", "--user", "show", WT_UNIT,
                    "-p", "ActiveState", "-p", "MainPID"], text=True)
                unit = dict(line.split("=", 1) for line in text.splitlines())
            if predecessor_ready(previous, unit, pathlib.Path("/proc", str(WT_PID)).exists()):
                check_predecessor()
                subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"], cwd=WT_QUEUE, check=True)
                break
            status("WAITING_FOR_SPLINTER_AND_WT_GATES")
            time.sleep(30)
        subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"], cwd=root, check=True)
        command = [sys.executable, str(root / "build_leanstore.py"),
            "--source-packet", plan["source_packet"], "--dependency-packet", plan["dependency_packet"],
            "--harness-archive", plan["harness_archive"], "--adapter-dir", str(root / "leanstore"),
            "--test-dir", str(root / "tests"), "--result-dir", plan["result_root"], "--execute"]
        with (root / "build-driver.log").open("x") as log:
            child = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
            status("BUILDING_AND_QUALIFYING_LEANSTORE", child_pid=child.pid, command=command)
            code = child.wait()
        require(code == 0, "native build/gates failed; preserve logs, no automatic retry")
        result = json.loads((pathlib.Path(plan["result_root"]) / "result.json").read_text())
        require(result.get("state") == "COMPLETE", "native build lacks completed result")
        status("COMPLETE_BUILD_AND_BINDING_GATES_ONLY", calibration="NOT_RUN", full_5b_sweeps="NOT_RUN")
    except Exception as error:
        status("FAILED", error=str(error))
        raise


if __name__ == "__main__":
    main()
