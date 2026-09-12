#!/usr/bin/env python3
"""Bounded, read-only JSON progress for tracked Axiom YCSB A/B/C/D/F.

Usage: python3 bench/summarize_axiom_point_candidate.py RESULT_DIR
Reads only named existing logs. No database traversal, subprocesses, live
queries, profiling, or service changes; timestamps do not prove liveness.
"""
import argparse
import csv
from datetime import datetime, timezone
import io
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
from summarize_rocks_candidate import (COUNTS, HB, add_age, errors,
                                       fields, integer, iostat_window,
                                       iso_timestamp, memory,
                                       progress as shared_progress, tail_text, utc)


# Axiom's final memory/routing reports can exceed the Rocks helper's 2 MiB
# tail and otherwise hide a completed Run summary. Remain bounded to 8 MiB,
# matching the existing Axiom scan helper, rather than scanning the whole log.
LOG_BYTES = 8 * 1024 * 1024


def binding(status, launch, result):
    if status.get("result_dir") != str(result):
        raise ValueError("tracked status result_dir does not match requested path")
    if launch.get("engine") != "axiom":
        raise ValueError("launch.env engine must be axiom")
    letter = launch.get("workload_letter", "")
    if letter not in tuple("ABCDF"):
        raise ValueError("launch.env workload_letter must be A/B/C/D/F; use the scan helper for E")
    for key in ("records", "operations"):
        if integer(status[key]) <= 0 or status[key] != launch.get(key):
            raise ValueError(f"missing, nonpositive or mismatched {key}")
    return letter


def progress(text, status, letter):
    if letter != "B":
        return shared_progress(text, status, letter)
    # B has exactly one READ or UPDATE per transaction. Normalize only B
    # workload heartbeats, preserving both the original scalar and final Run
    # summaries. Do not mistake INSERT-only load heartbeats for workload.
    normalized = []
    last_raw = None
    phase = "workload" if status.get("phases", "").strip() == "run" else None
    for line in text.splitlines():
        if line.startswith("Load threads:"):
            phase = "load"
        elif line.startswith("Run threads:"):
            phase = "workload"
        match = HB.fullmatch(line)
        if match:
            counts = {name: integer(value) for name, value in COUNTS.findall(match.group(4))}
            if "READ" in counts or "UPDATE" in counts:
                phase = "workload"
            elif "INSERT" in counts and phase is None:
                phase = "load"
            last_raw = integer(match.group(3))
            if phase == "workload":
                if not any(name in counts for name in ("READ", "UPDATE")) and last_raw:
                    raise ValueError("B workload heartbeat has no READ or UPDATE counter")
                total = counts.get("READ", 0) + counts.get("UPDATE", 0)
                begin, end = match.span(3)
                line = line[:begin] + str(total) + line[end:]
        normalized.append(line)
    out = shared_progress("\n".join(normalized), status, letter)
    if "raw_heartbeat_operations" in out:
        out["raw_heartbeat_operations"] = last_raw
    if out["phase"] != "load" and "operations" in out and "counter_basis" not in out:
        out["counter_basis"] = "READ + UPDATE histogram counts: one per B transaction"
    return out


def snapshot(result, seconds, stale_after):
    status = fields(result / "tracked-service.status")
    launch = fields(result / "launch.env")
    letter = binding(status, launch, result)
    now = datetime.now(timezone.utc).timestamp()
    out = {"captured_utc": utc(now), "result_dir": str(result), "engine": "axiom",
           "workload": letter, "unit": status.get("unit"), "child_state": status.get("state"),
           "tracked_exit": status.get("exit"), "service_pid": status.get("service_pid"),
           "ycsb_pid": status.get("ycsb_pid"), "warnings": []}
    try:
        text = tail_text(result / "run.log", LOG_BYTES)
        # Preserve error evidence even if a malformed heartbeat cannot be used.
        out["error_markers"] = errors(text)
        out["progress"] = progress(text, status, letter)
        add_age(out["progress"], "heartbeat_utc", now, stale_after)
    except (OSError, ValueError, KeyError) as error:
        out["progress"] = {"unavailable": str(error)}
    try:
        out["memory"] = memory(result, status, now, stale_after)
    except (OSError, ValueError, csv.Error) as error:
        out["memory"] = {"unavailable": str(error)}
    try:
        out["io_window"] = iostat_window(tail_text(result / "iostat.log", 512 * 1024), seconds, "nvme1n1")
        add_age(out["io_window"], "to_utc", now, stale_after)
    except (OSError, ValueError) as error:
        out["io_window"] = {"unavailable": str(error)}
    for section in ("progress", "memory", "io_window"):
        if out.get(section, {}).get("stale") and status.get("state") != "EXITED":
            out["warnings"].append(f"{section} telemetry is stale; no liveness query was made")
    out["notes"] = ["Workload rates count top-level YCSB transactions: B uses READ + UPDATE; F uses READ.",
                    "Final Run summaries are authoritative; failed-operation markers are reported separately.",
                    "Device I/O includes all host traffic, not only the database.",
                    "RSS, peak capture and time-report HWM are distinct measurements.",
                    "An exited-incomplete run is never presented as successful completion."]
    return out


def self_test():
    status = {"state": "RUNNING", "records": "100", "operations": "20", "phases": "load run"}
    load = "Load threads: 16\n2026-09-11 00:00:10 10 sec: 100 operations; [INSERT: Count=100]\n"
    assert progress(load, status, "B")["operations"] == 100
    assert progress(load, status, "B")["phase"] == "load"
    transition = progress(load + "Run threads: 96\n", status, "B")
    assert transition["phase"] == "workload" and "operations" not in transition
    run = "Run threads: 96\n2026-09-11 00:00:10 0 sec: 0 operations;\n" + \
          "2026-09-11 00:00:20 10 sec: 999 operations; [READ: Count=9] [UPDATE: Count=1]\n" + \
          "2026-09-11 00:00:30 20 sec: 998 operations; [READ: Count=18] [UPDATE: Count=2]\n"
    measured = progress(load + run, status, "B")
    assert measured["operations"] == 20 and measured["raw_heartbeat_operations"] == 998
    assert measured["percent"] == 100 and measured["cumulative_ops_s"] == 1
    assert measured["recent_ops_s"] == 1 and measured["last_complete_10s_ops_s"] == 1
    assert "READ + UPDATE" in measured["counter_basis"]
    # A bounded tail may start after Run threads; operation labels identify B.
    assert progress(run.splitlines()[-1] + "\n", status, "B")["operations"] == 20
    f = "Run threads: 96\n2026-09-11 00:00:10 10 sec: 15 operations; [READ: Count=10] [UPDATE: Count=5]\n" + \
        "2026-09-11 00:00:20 20 sec: 30 operations; [READ: Count=20] [UPDATE: Count=10]\n"
    measured = progress(f, status, "F")
    assert measured["operations"] == 20 and measured["raw_heartbeat_operations"] == 30
    assert measured["recent_ops_s"] == 1 and "READ count" in measured["counter_basis"]
    final = run + "Run runtime(sec): 21\nRun operations(ops): 20\nRun throughput(ops/sec): 0.95\n"
    exited = dict(status, state="EXITED", exit="0")
    complete = progress(final, exited, "B")
    assert complete["phase"] == "complete" and complete["cumulative_ops_s"] == 0.95
    assert complete["counter_basis"] == "final Run operations(ops) summary"
    assert progress(final, status, "B")["phase"] == "cleanup"
    assert progress(final.replace("operations(ops): 20", "operations(ops): 19"), exited, "B")["phase"] == "exited_incomplete"
    assert progress(final, dict(exited, exit="1"), "B")["phase"] == "exited_incomplete"
    class BytesPath:
        def __init__(self, data):
            self.data = data
        def open(self, mode):
            return io.BytesIO(self.data)
    partial = tail_text(BytesPath((run + "Run operations(ops): 2").encode()), LOG_BYTES)
    assert progress(partial, exited, "B")["phase"] == "exited_incomplete"
    assert "run_operations(ops)" not in progress(partial, exited, "B")["summaries"]
    retained = progress(run, dict(status, load_seconds="5", load_ops_per_sec="20"), "B")
    assert retained["summaries"]["load_runtime(sec)"] == 5
    age = {"sample_utc": "2026-09-11T00:00:00Z"}
    add_age(age, "sample_utc", iso_timestamp("2026-09-11T00:00:31Z"), 30)
    assert age["stale"] and age["age_s"] == 31
    for name in ("READ-FAILED", "READ_FAILED", "UPDATE-FAILED", "UPDATE_FAILED"):
        assert errors(f"[{name}: Count=0]\n")["matching_lines"] == 0
        assert errors(f"[{name}: Count=1]\n")["matching_lines"] == 1
    assert errors("[axiom-scan] db_errors=0\n")["matching_lines"] == 0
    assert errors("[axiom-scan] db_errors=1\n")["matching_lines"] == 1
    for letter in "ABCDF":
        launch = {"engine": "axiom", "workload_letter": letter, "records": "100", "operations": "20"}
        assert binding(dict(status, result_dir="/fixture"), launch, Path("/fixture")) == letter
    for invalid in (dict(launch, engine="rocks"), dict(launch, workload_letter="E"),
                    dict(launch, workload_letter=""), dict(launch, operations="21")):
        try:
            binding(dict(status, result_dir="/fixture"), invalid, Path("/fixture"))
        except ValueError:
            pass
        else:
            raise AssertionError("invalid launch binding accepted")
    assert fields(BytesPath(b"state=RUNNING\nexit=1\nstate=EXITED\nexit=0\n")) == {"state": "EXITED", "exit": "0"}
    print(json.dumps({"self_test": "PASS"}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result_dir", nargs="?")
    parser.add_argument("--window-seconds", type=int, default=60)
    parser.add_argument("--stale-after-seconds", type=int, default=30)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if not args.result_dir or not 1 <= args.window_seconds <= 120 or args.stale_after_seconds <= 0:
        parser.error("provide RESULT_DIR, a window of 1--120 seconds and positive staleness threshold")
    try:
        result = Path(args.result_dir).resolve(strict=True)
        print(json.dumps(snapshot(result, args.window_seconds, args.stale_after_seconds),
                         allow_nan=False, separators=(",", ":")))
    except (OSError, KeyError, ValueError) as error:
        print(json.dumps({"error": str(error)}))
        sys.exit(1)


if __name__ == "__main__":
    main()
