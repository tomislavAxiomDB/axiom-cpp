#!/usr/bin/env python3
"""Queue a frozen 5 GiB sweep strictly after the exact running 6 GiB sweep."""
import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import time

from controller import (ROOT, PRIOR_BF, PRIOR_UNIT, CACHE_MIB, BINARY_SHA,
                        LIBRARY_SHA, command, hashes, live, new, require, utc)

PRIOR_PID = "3906943"
QUEUE_PREFIX = "axiom-splinter-5g-queue.20260920."
CAMPAIGN_PREFIX = "axiom-splinter-5g-af-5b.20260920."


def process_ticks(pid):
    try:
        return pathlib.Path("/proc", str(pid), "stat").read_text().rsplit(") ", 1)[1].split()[19]
    except FileNotFoundError:
        return None


def validate_plan(plan):
    require(plan["predecessor_root"] == str(PRIOR_BF) and
            plan["predecessor_unit"] == PRIOR_UNIT and plan["predecessor_pid"] == PRIOR_PID,
            "wrong prerequisite campaign identity")
    require(plan["predecessor_ticks"].isdigit() and int(plan["predecessor_ticks"]) > 0,
            "missing prerequisite start ticks")
    require(plan["cache_mib"] == 5120 and plan["order"] == list("ABCDEF"),
            "wrong cache or workload scope")
    for key, prefix in (("queue_root", QUEUE_PREFIX), ("campaign_root", CAMPAIGN_PREFIX)):
        path = pathlib.Path(plan[key])
        require(path.parent == pathlib.Path("/home/ubuntu") and
                re.fullmatch(re.escape(prefix) + r"[A-Za-z0-9]{8}", path.name),
                "invalid persistent directory " + key)
    queue_tag = pathlib.Path(plan["queue_root"]).name.rsplit(".", 1)[1]
    campaign_tag = pathlib.Path(plan["campaign_root"]).name.rsplit(".", 1)[1]
    require(plan["queue_unit"] == f"axiom-ycsb-splinter-5g-queue-20260920-{queue_tag}.service" and
            plan["campaign_unit"] == f"axiom-ycsb-splinter-5g-af-sweep-5b-20260920-{campaign_tag}.service",
            "unit/directory mismatch")


def readiness(plan, state, system, observed_ticks):
    """Pure fail-closed gate; no launch or storage operation is performed here."""
    validate_plan(plan)
    require(str(state.get("controller_pid")) == plan["predecessor_pid"],
            "prerequisite controller identity changed")
    phase = state.get("state")
    require(phase in ("LAUNCHING", "RUNNING", "BETWEEN_RUNS", "COMPLETE"),
            "prerequisite did not complete successfully: " + str(phase))
    completed = state.get("completed", {})
    require(set(completed) <= set("BCDEF") and
            all(v.get("validation") == "PASS" for v in completed.values()),
            "invalid prerequisite completion records")
    if phase == "COMPLETE":
        require(set(completed) == set("BCDEF"), "prerequisite F or another arm is missing")
    require(observed_ticks in (None, plan["predecessor_ticks"]),
            "prerequisite PID was reused")
    if system["ActiveState"] in ("active", "activating", "deactivating"):
        require(system["MainPID"] == plan["predecessor_pid"] or
                (phase == "COMPLETE" and system["MainPID"] == "0"),
                "prerequisite unit now owns another process")
        require(observed_ticks is not None or phase == "COMPLETE",
                "prerequisite disappeared before completion")
        return False  # Includes the normal COMPLETE -> service-exit transition.
    require(system == {"MainPID": "0", "ActiveState": "inactive"} and
            observed_ticks is None and phase == "COMPLETE",
            "prerequisite is not successfully complete and inactive")
    return True


def prepare(destination):
    destination = destination.absolute()
    require(destination.parent == pathlib.Path("/home/ubuntu") and
            re.fullmatch(re.escape(QUEUE_PREFIX) + r"[A-Za-z0-9]{8}", destination.name),
            "expected fresh root-filesystem queue directory")
    require(destination.is_dir() and destination.resolve() == destination and
            not any(destination.iterdir()), "queue directory must exist and be empty")
    require(shutil.disk_usage(destination).free > 2 * 2**30, "insufficient persistent space")
    require(live(PRIOR_UNIT) == {"MainPID": PRIOR_PID, "ActiveState": "active"},
            "the authorized prerequisite is not the running campaign")
    prior_state = json.loads((PRIOR_BF / "campaign-status.json").read_text())
    prior_plan = json.loads((PRIOR_BF / "campaign.json").read_text())
    ticks = process_ticks(PRIOR_PID)
    require(str(prior_state["controller_pid"]) == PRIOR_PID and ticks is not None and
            prior_plan["order"] == list("BCDEF") and prior_plan["cache_mib"] == 6144 and
            prior_plan["run_clients"] == 96 and prior_plan["binary_sha256"] == BINARY_SHA and
            prior_plan["library_sha256"] == LIBRARY_SHA, "prerequisite plan mismatch")
    command("sha256sum", "-c", "campaign-inputs.sha256", cwd=PRIOR_BF)
    campaign = pathlib.Path(command("mktemp", "-d", "/home/ubuntu/" + CAMPAIGN_PREFIX + "XXXXXXXX"))
    queue_tag, campaign_tag = destination.name.rsplit(".", 1)[1], campaign.name.rsplit(".", 1)[1]
    for name in ("controller.py", "runner.sh", "validate.py", "test_gates.py", "qualify.py",
                 "README.md", "queue_sweep.py", "test_queue.py"):
        shutil.copy2(ROOT / name, destination / name)
    # Use the already-frozen, unchanged helpers, not mutable repository copies.
    for name in ("sample_process_system_io.sh", "stop_tracked_ycsb_run.sh",
                 "validate_ycsb_5b.py", "progress.py"):
        shutil.copy2(PRIOR_BF / name, destination / name)
    shutil.copy2(PRIOR_BF / "campaign-status.json", destination / "predecessor-at-queue-time.json")
    plan = {"queue_root": str(destination), "queue_unit":
            f"axiom-ycsb-splinter-5g-queue-20260920-{queue_tag}.service",
            "campaign_root": str(campaign), "campaign_unit":
            f"axiom-ycsb-splinter-5g-af-sweep-5b-20260920-{campaign_tag}.service",
            "predecessor_root": str(PRIOR_BF), "predecessor_unit": PRIOR_UNIT,
            "predecessor_pid": PRIOR_PID, "predecessor_ticks": ticks,
            "cache_mib": CACHE_MIB, "order": list("ABCDEF"), "prepared_utc": utc()}
    validate_plan(plan)
    new(destination / "queue.json", json.dumps(plan, indent=2) + "\n")
    hashes(destination, [str(PRIOR_BF / name) for name in ("campaign.json", "campaign-inputs.sha256")],
           "prerequisite-inputs.sha256")
    names = [p.name for p in sorted(destination.iterdir()) if p.is_file()]
    hashes(destination, names, "queue-inputs.sha256")
    print(json.dumps(plan, indent=2))


def publish(state, **details):
    path = ROOT / "queue-status.json.tmp"
    path.write_text(json.dumps({"state": state, "updated_utc": utc(),
        "queue_pid": os.getpid(), "queue_start_ticks": process_ticks(os.getpid()), **details}, indent=2) + "\n")
    path.replace(ROOT / "queue-status.json")


def run_stage(name, argv):
    with (ROOT / (name + ".log")).open("x") as stream:
        result = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT, timeout=1800)
    require(result.returncode == 0, name + " failed; preserve its log, no automatic retry")


def main():
    plan = json.loads((ROOT / "queue.json").read_text())
    validate_plan(plan)
    require(plan["queue_root"] == str(ROOT) and live(plan["queue_unit"])["MainPID"] == str(os.getpid()),
            "queue process identity mismatch")
    require(not (ROOT / "queue-status.json").exists(), "queue already launched; no automatic restart")
    phase = "WAITING_FOR_6G_COMPLETION"
    try:
        command("sha256sum", "-c", "queue-inputs.sha256", cwd=ROOT)
        command("sha256sum", "-c", "prerequisite-inputs.sha256", cwd=ROOT)
        while True:
            if (ROOT / "STOP_AFTER_CURRENT").exists():
                publish("STOPPED_BEFORE_LAUNCH", campaign_root=plan["campaign_root"])
                return
            # Read the unit before the state so an exited service has a final state file.
            system = live(plan["predecessor_unit"])
            state = json.loads((PRIOR_BF / "campaign-status.json").read_text())
            if readiness(plan, state, system, process_ticks(plan["predecessor_pid"])):
                break
            publish(phase, campaign_root=plan["campaign_root"], predecessor_arm=state.get("active_arm"),
                    predecessor_completed=list(state.get("completed", {})))
            time.sleep(15)
        command("sha256sum", "-c", "prerequisite-inputs.sha256", cwd=ROOT)
        command("sha256sum", "-c", "queue-inputs.sha256", cwd=ROOT)
        new(ROOT / "predecessor-completion.json", json.dumps(state, indent=2) + "\n")
        campaign = pathlib.Path(plan["campaign_root"])
        phase = "PREPARING_5G"
        publish(phase, campaign_root=str(campaign))
        run_stage("prepare", ["python3", str(ROOT / "controller.py"), "--prepare", str(campaign)])
        phase = "QUALIFYING_5G"
        publish(phase, campaign_root=str(campaign))
        run_stage("qualification", ["python3", str(campaign / "qualify.py")])
        run_stage("check", ["python3", str(campaign / "controller.py"), "--check"])
        if (ROOT / "STOP_AFTER_CURRENT").exists() or (campaign / "STOP_AFTER_CURRENT").exists():
            publish("STOPPED_BEFORE_LAUNCH", campaign_root=str(campaign))
            return
        require(live(plan["campaign_unit"]) == {"MainPID": "0", "ActiveState": "inactive"},
                "5 GiB controller already exists")
        phase = "LAUNCHING_5G"
        publish(phase, campaign_root=str(campaign))
        command("systemd-run", "--user", "--quiet", "--collect", f"--unit={plan['campaign_unit']}",
                "--property=Type=exec", "--property=KillMode=control-group", "--property=LimitCORE=0",
                f"--property=StandardOutput=append:{campaign}/controller.log",
                f"--property=StandardError=append:{campaign}/controller.log",
                "--setenv=PYTHONUNBUFFERED=1", "python3", str(campaign / "controller.py"))
        current = live(plan["campaign_unit"])
        require(current["ActiveState"] in ("active", "activating") and int(current["MainPID"]) > 0,
                "5 GiB controller did not start")
        publish("HANDED_OFF", campaign_root=str(campaign), campaign_unit=plan["campaign_unit"],
                campaign_pid=current["MainPID"], campaign_start_ticks=process_ticks(current["MainPID"]))
        hashes(ROOT, ["queue-status.json", "predecessor-completion.json", "prepare.log",
                      "qualification.log", "check.log"], "queue-results.sha256")
        print(f"{utc()} handed off to {plan['campaign_unit']}", flush=True)
    except Exception as exc:
        publish("HALTED", failed_phase=phase, campaign_root=plan["campaign_root"], error=str(exc))
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prepare", type=pathlib.Path)
    args = parser.parse_args()
    if args.prepare:
        prepare(args.prepare)
    else:
        main()
