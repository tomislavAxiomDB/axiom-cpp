#!/usr/bin/env python3
"""One read-only campaign poll; survives chat/tool-store resets.

Uses the active arm's frozen progress reader. Does not launch, stop, modify or
open any database. Repeated scheduling and user updates remain caller-owned.
"""
import argparse
import json
import pathlib
import re
import subprocess


def reference_beats(lines, letter, phase):
    """Use exact reported elapsed times; never interpolate a missing window."""
    active_phase = "LOAD"
    beats = {}
    for line in lines:
        if line.startswith("Run threads:"):
            active_phase = "WORKLOAD"
        match = re.match(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;(.*)", line)
        if not match or active_phase != phase:
            continue
        stamp, seconds, count, details = match.groups()
        if phase == "WORKLOAD" and letter == "F":
            read = re.search(r"\[READ: Count=(\d+)\b", details)
            if read is None:
                continue
            count = read[1]
        beats[int(seconds)] = {"utc": stamp, "operations": int(count)}
    return beats


def compare_window(progress, beats, final_rate):
    seconds = progress["seconds"]
    if seconds <= 0 or seconds not in beats:
        return {"kind": "BASELINE_FINISHED" if beats and seconds > max(beats)
                else "NO_EXACT_WINDOW", "final_phase_ops_s": final_rate}
    baseline = beats[seconds]
    if not baseline["operations"]:
        return {"kind": "NO_COMPLETED_OPERATIONS"}
    report = {"kind": "MATCHED_ELAPSED", "seconds": seconds, "utc": baseline["utc"],
              "operations": baseline["operations"],
              "cumulative_ops_s": baseline["operations"] / seconds,
              "candidate_change_pct": 100 * (progress["operations"] / baseline["operations"] - 1)}
    window = progress.get("recent_seconds", 0)
    if window > 0 and seconds - window in beats:
        rate = (baseline["operations"] - beats[seconds - window]["operations"]) / window
        report.update(recent_seconds=window, recent_ops_s=rate)
        if rate > 0 and "recent_ops_s" in progress:
            report["candidate_recent_change_pct"] = 100 * (progress["recent_ops_s"] / rate - 1)
    return report


def compare_baseline(root, letter, progress):
    plan = json.loads((root / "campaign.json").read_text())
    summary_path = pathlib.Path(plan["baselines"][letter]["splinter_6g"])
    summary = json.loads(summary_path.read_text())
    if not (summary["validation"] == "PASS" and summary["workload"] == letter and
            summary["records"] == 5_000_000_000 and summary["engine"] == "splinter" and
            summary["cache_capacity_bytes"] == 6 * 1024**3 and
            summary["metrics"]["Run threads"] == 96):
        raise ValueError("not the validated 6 GiB / 96-client reference")
    with (summary_path.parent / "run.log").open() as source:
        beats = reference_beats(source, letter, progress["kind"])
    phase = "Load" if progress["kind"] == "LOAD" else "Run"
    return compare_window(progress, beats, summary["metrics"][phase + " throughput(ops/sec)"])


def poll(root, arm=None):
    state = json.loads((root / "campaign-status.json").read_text())
    report = {"campaign": state["state"], "updated_utc": state.get("updated_utc"),
              "arm": state.get("active_arm"), "completed": list(state.get("completed", {})),
              "error": state.get("error")}
    if arm is not None:
        # Read-only explicit selection for a separately authorized continuation.
        # Keep the original campaign's HALTED state visible, never rewrite it.
        if not re.fullmatch(r"[ABCDEF]", arm):
            raise ValueError("invalid explicit workload arm")
        report.update(arm=arm, explicit_arm=True)
    letter = report["arm"]
    if ((state["state"] != "RUNNING" and arm is None)
            or not re.fullmatch(r"[ABCDEF]", letter or "")):
        return report
    child = root / "runs" / letter
    if not (child / "tracked-service.status").exists():
        report["phase"] = "PREPARING_ARM"
        return report
    process = subprocess.run(["python3", "-B", str(child / "progress.py")],
                             capture_output=True, text=True, timeout=10, check=True)
    progress = json.loads(process.stdout)
    report.update(state=progress["state"], progress=progress.get("progress"),
                  phase_metrics=progress.get("phase_metrics_in_tail"),
                  rss_GiB=progress.get("resources_recent", {}).get("rss_GiB"))
    if progress.get("progress"):
        try:
            report["baseline_6g"] = compare_baseline(root, letter, progress["progress"])
        except (ValueError, KeyError, OSError) as error:
            # A comparison failure is not a database failure. Keep live progress
            # visible and expose the missing evidence instead of inventing a rate.
            report["baseline_6g"] = {"kind": "UNAVAILABLE", "error": str(error)}
    if (child / "run.log").exists():
        errors = subprocess.run([
            "rg", "-n", "--max-count", "20",
            r"FATAL:|terminate called|Assertion .*failed|Segmentation fault|"
            r"_FAILED: Count=[1-9]|-FAILED: Count=[1-9]|No space left on device",
            str(child / "run.log")], capture_output=True, text=True, timeout=10)
        if errors.returncode not in (0, 1):
            raise RuntimeError("error-log check failed: " + errors.stderr)
        report["error_matches"] = errors.stdout.splitlines()
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("campaign", type=pathlib.Path)
    parser.add_argument("--arm", choices=tuple("ABCDEF"), help="Read a named arm without changing the campaign")
    args = parser.parse_args()
    print(json.dumps(poll(args.campaign, args.arm), separators=(",", ":")))
