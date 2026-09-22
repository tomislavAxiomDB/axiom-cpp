#!/usr/bin/env python3
"""Wait for the exact Splinter sweep, then build/qualify WT, never benchmark it."""
import argparse
import json
import os
import pathlib
import subprocess
import sys
import time

from build_wiredtiger import PREDECESSOR, PREDECESSOR_UNIT, SPINLOCK_TYPES, check_predecessor, require


def stamp():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("queue_root", type=pathlib.Path)
    args = parser.parse_args()
    root = args.queue_root.resolve()
    require(root.parent == pathlib.Path("/home/ubuntu"), "queue must be persistent")
    plan = json.loads((root / "queue.json").read_text())
    spinlock_type = plan.get("spinlock_type", "pthread")
    require(spinlock_type in SPINLOCK_TYPES, "unsupported WT spinlock type")
    require(plan["predecessor"] == str(PREDECESSOR) and
            plan["predecessor_unit"] == PREDECESSOR_UNIT, "wrong predecessor")
    subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"], cwd=root, check=True)
    identity = {"pid": os.getpid(), "started_utc": stamp(),
                "start_ticks": pathlib.Path("/proc/self/stat").read_text().split(") ", 1)[1].split()[19],
                "unit": plan["unit"], "predecessor": str(PREDECESSOR),
                "spinlock_type": spinlock_type,
                "result_root": plan["result_root"]}

    def status(state, **extra):
        data = dict(identity, state=state, updated_utc=stamp(), **extra)
        temporary = root / "queue-status.json.tmp"
        temporary.write_text(json.dumps(data, indent=2) + "\n")
        temporary.replace(root / "queue-status.json")
        print(json.dumps(data), flush=True)

    try:
        while True:
            path = PREDECESSOR / "campaign-status.json"
            if path.exists():
                previous = json.loads(path.read_text())
                state = previous.get("state")
                if state == "HALTED":
                    from splinter_after_failed_e import is_ready
                    if is_ready(previous):
                        check_predecessor()
                        break
                require(state not in ("FAILED", "CANCELLED", "ERROR", "STOPPED"),
                        "predecessor failed or was cancelled; no automatic retry")
                if state == "COMPLETE":
                    unit_text = subprocess.check_output([
                        "systemctl", "--user", "show", PREDECESSOR_UNIT,
                        "-p", "ActiveState", "-p", "MainPID"], text=True)
                    unit = dict(line.split("=", 1) for line in unit_text.splitlines())
                    if unit == {"ActiveState": "inactive", "MainPID": "0"}:
                        check_predecessor()  # Exact plan, all arms, PID exit, hashes.
                        break
            status("WAITING_FOR_SPLINTER_5G_COMPLETION")
            time.sleep(30)
        subprocess.run(["sha256sum", "--check", "--quiet", "queue-inputs.sha256"], cwd=root, check=True)
        command = [sys.executable, str(root / "build_wiredtiger.py"),
                   "--source-packet", plan["source_packet"],
                   "--dependency-packet", plan["dependency_packet"],
                   "--harness-archive", plan["harness_archive"],
                   "--adapter-dir", str(root / "wiredtiger"),
                   "--test-dir", str(root / "tests"),
                   "--result-dir", plan["result_root"], "--spinlock-type", spinlock_type, "--execute"]
        status("BUILDING_AND_QUALIFYING_WIREDTIGER", command=command)
        with (root / "build-driver.log").open("x") as log:
            child = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
            status("BUILDING_AND_QUALIFYING_WIREDTIGER", child_pid=child.pid, command=command)
            code = child.wait()
        require(code == 0, "build/qualification failed; inspect preserved logs, no automatic retry")
        result = json.loads((pathlib.Path(plan["result_root"]) / "result.json").read_text())
        require(result.get("state") == "COMPLETE", "build lacks completed result")
        require(result.get("spinlock_type") == spinlock_type, "build used a different locking policy")
        status("COMPLETE_BUILD_AND_BINDING_GATES_ONLY", calibration="NOT_RUN", full_5b_sweeps="NOT_RUN")
    except Exception as error:
        status("FAILED", error=str(error))
        raise


if __name__ == "__main__":
    main()
