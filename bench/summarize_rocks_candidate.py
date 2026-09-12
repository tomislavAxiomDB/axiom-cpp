#!/usr/bin/env python3
"""Bounded, read-only JSON progress snapshot for tracked RocksDB YCSB A--F.

Usage: python3 bench/summarize_rocks_candidate.py RESULT_DIR [--window-seconds 60]
Only named existing logs are read: no database traversal, subprocess, runtime
query, new profiling, or service change. Timestamps do not prove liveness.
"""
import argparse
import csv
from datetime import datetime, timezone
import io
import json
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
from summarize_scan_candidate import (HB, SUMMARY, fields, integer, iostat_window,
                                      iso_timestamp, number, tail_text, tsv_rows, utc)


COUNTS = re.compile(r"\[([A-Z_-]+):[^\]]*?\bCount=([0-9]+)")
ERROR = re.compile(r"\bFATAL\b|\bERROR\b|\b(?:IOError|Corruption):|"
                   r"Assertion .{0,160}failed|terminate called|Segmentation fault|"
                   r"\b(?:Get|Read|Update|Insert|Scan|Delete) failed\b")
ERROR_COUNTER = re.compile(r"\b(?:background_errors|read_errors|write_errors|db_errors)=([0-9]+)")
LOG_BYTES = 2 * 1024 * 1024


def binding(status, launch, result):
    if status.get("result_dir") != str(result):
        raise ValueError("tracked status result_dir does not match requested path")
    if launch.get("engine") != "rocks":
        raise ValueError("launch.env engine must be rocks")
    letter = launch.get("workload_letter", "")
    if letter not in tuple("ABCDEF"):
        raise ValueError("launch.env workload_letter must be A--F")
    for key in ("records", "operations"):
        if integer(status[key]) <= 0 or status[key] != launch.get(key):
            raise ValueError(f"missing, nonpositive or mismatched {key}")
    return letter


def progress(text, status, letter):
    phase = None
    heartbeats = []
    summaries = {}
    for line in text.splitlines():
        if line.startswith("Load threads:"):
            phase = "load"
        elif line.startswith("Run threads:"):
            phase = "workload"
        summary = SUMMARY.fullmatch(line)
        if summary:
            prefix, metric, value = summary.groups()
            value = number(value)
            if value < 0:
                raise ValueError("negative final summary")
            if metric == "operations(ops)":
                if not value.is_integer():
                    raise ValueError("noninteger final operation count")
                value = int(value)
            summaries[f"{prefix.lower()}_{metric}"] = value
            phase = "workload" if prefix == "Run" else "load"
        heartbeat = HB.fullmatch(line)
        if not heartbeat:
            continue
        stamp, elapsed, raw_count, metrics = heartbeat.groups()
        counts = {name: integer(value) for name, value in COUNTS.findall(metrics)}
        inferred = phase
        if any(name in counts for name in ("READ", "UPDATE", "SCAN", "READ-MODIFY-WRITE")):
            inferred = "workload"
        elif "INSERT" in counts and inferred is None:
            inferred = "load"
        elif inferred is None and status.get("phases", "").strip() == "run":
            inferred = "workload"
        phase = inferred or phase
        raw_count = integer(raw_count)
        count = raw_count
        if inferred == "workload" and letter == "F":
            # Every F transaction has one READ; RMW additionally counts an
            # UPDATE in the scalar heartbeat. That scalar is not transactions.
            count = counts.get("READ", 0 if raw_count == 0 else None)
        heartbeats.append({"phase": inferred, "stamp": stamp, "elapsed": integer(elapsed),
                           "count": count, "raw_count": raw_count})

    # Runner status retains load timing even if its log summary has aged out of
    # the bounded tail. Never invent a final count from the configured target.
    for phase_name in ("load", "run"):
        for suffix, metric in (("seconds", "runtime(sec)"), ("ops_per_sec", "throughput(ops/sec)")):
            key = f"{phase_name}_{suffix}"
            if status.get(key):
                value = number(status[key])
                if value < 0:
                    raise ValueError("negative tracked summary")
                summaries.setdefault(f"{phase_name}_{metric}", value)
    final_count = summaries.get("run_operations(ops)")
    final_rate = summaries.get("run_throughput(ops/sec)")
    has_final = final_count is not None and final_rate is not None
    expected = integer(status["operations"] if phase == "workload" or has_final else status["records"])
    if expected <= 0:
        raise ValueError("nonpositive expected count")
    phase_out = "cleanup" if has_final else phase or "unknown"
    if status.get("state") == "EXITED":
        phase_out = ("complete" if status.get("exit") == "0" and has_final and final_count == expected
                     else "exited_incomplete")
    result = {"phase": phase_out, "expected_operations": expected, "summaries": summaries}
    if heartbeats:
        latest = heartbeats[-1]
        if latest["phase"] != phase:
            result["heartbeat_unavailable"] = "latest heartbeat predates the phase transition"
        elif latest["count"] is None:
            result["heartbeat_unavailable"] = "F heartbeat has no READ transaction counter"
        else:
            count, elapsed = latest["count"], latest["elapsed"]
            result.update(heartbeat_utc=latest["stamp"].replace(" ", "T") + "Z",
                          elapsed_s=elapsed, operations=count, percent=100 * count / expected,
                          cumulative_ops_s=count / elapsed if elapsed else None,
                          raw_heartbeat_operations=latest["raw_count"])
            if phase == "workload" and letter == "F":
                result["counter_basis"] = "READ count: one per F transaction"
            valid_pair = lambda a, b: (a["phase"] == b["phase"] == phase and
                                       a["count"] is not None and b["count"] is not None and
                                       b["elapsed"] > a["elapsed"] and b["count"] >= a["count"])
            if len(heartbeats) >= 2 and valid_pair(heartbeats[-2], latest):
                previous = heartbeats[-2]
                seconds = elapsed - previous["elapsed"]
                result.update(recent_interval_s=seconds, recent_ops_s=(count - previous["count"]) / seconds)
            for previous, current in reversed(list(zip(heartbeats, heartbeats[1:]))):
                if valid_pair(previous, current) and current["elapsed"] - previous["elapsed"] == 10:
                    result.update(last_complete_10s_ops_s=(current["count"] - previous["count"]) / 10,
                                  last_complete_10s_end_utc=current["stamp"].replace(" ", "T") + "Z")
                    break
    if has_final:
        result.update(operations=final_count, percent=100 * final_count / expected,
                      cumulative_ops_s=final_rate, elapsed_s=summaries.get("run_runtime(sec)"),
                      counter_basis="final Run operations(ops) summary")
    return result


def errors(text):
    matches = [line[:1000] for line in text.splitlines()
               if ERROR.search(line) or
               any(integer(value) > 0 for value in ERROR_COUNTER.findall(line)) or
               any((name.endswith("-FAILED") or name.endswith("_FAILED")) and integer(value) > 0
                   for name, value in COUNTS.findall(line))]
    return {"scope": "bounded run.log tail only; absence is not a full correctness gate",
            "matching_lines": len(matches), "latest_markers": matches[-10:]}


def add_age(value, key, now, stale_after):
    if key in value:
        value["age_s"] = now - iso_timestamp(value[key])
        value["stale"] = value["age_s"] > stale_after


def memory(result, status, now, stale_after):
    rows, invalid = tsv_rows(result / "fast-rss-samples.tsv", 32768)
    output = {"unavailable": "no complete valid RSS row"}
    for row in reversed(rows):
        try:
            stamp = integer(row["unix_us"]) / 1e6
            rss, hwm = integer(row["vmrss_kib"]), integer(row["vmhwm_kib"])
            if row["pid"] != status.get("ycsb_pid"):
                raise ValueError("RSS row PID does not match tracked YCSB PID")
            output = {"source": "existing_fast_rss", "sample_utc": utc(stamp),
                      "rss_GiB": rss / 1048576, "hwm_GiB": hwm / 1048576}
            if rss > hwm:
                output["sampling_note"] = "VmRSS exceeds independently sampled VmHWM; values preserved"
            break
        except (KeyError, ValueError):
            invalid += 1
    output["invalid_rows_skipped"] = invalid
    add_age(output, "sample_utc", now, stale_after)
    try:
        peak = fields(result / "fast-rss-peak.meta")
        if peak.get("pid") != status.get("ycsb_pid"):
            raise ValueError("peak RSS PID mismatch")
        output["captured_peak_rss_GiB"] = integer(peak["observed_vmrss_kib"]) / 1048576
        output["peak_capture_utc"] = utc(integer(peak["observed_unix_us"]) / 1e6)
    except (OSError, KeyError, ValueError) as error:
        output["peak_capture_unavailable"] = str(error)
    try:
        report = tail_text(result / "time.log", 65536)
        match = re.search(r"Maximum resident set size \(kbytes\):\s*([0-9]+)", report)
        if match:
            output["time_report_hwm_GiB"] = integer(match.group(1)) / 1048576
    except OSError:
        pass
    return output


def snapshot(result, seconds, stale_after):
    status = fields(result / "tracked-service.status")
    launch = fields(result / "launch.env")
    letter = binding(status, launch, result)
    now = datetime.now(timezone.utc).timestamp()
    out = {"captured_utc": utc(now), "result_dir": str(result), "engine": "rocks",
           "workload": letter, "unit": status.get("unit"), "child_state": status.get("state"),
           "tracked_exit": status.get("exit"), "service_pid": status.get("service_pid"),
           "ycsb_pid": status.get("ycsb_pid"), "warnings": []}
    try:
        text = tail_text(result / "run.log", LOG_BYTES)
        out["progress"] = progress(text, status, letter)
        add_age(out["progress"], "heartbeat_utc", now, stale_after)
        out["error_markers"] = errors(text)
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
    out["notes"] = ["Rates count top-level YCSB transactions; F uses READ counts before the final summary.",
                    "Device I/O includes all host traffic, not only the database.",
                    "RSS, peak capture and time-report HWM are distinct measurements.",
                    "An exited-incomplete run is never presented as successful completion."]
    return out


def self_test():
    status = {"state": "RUNNING", "records": "100", "operations": "20", "phases": "load run"}
    load = "Load threads: 16\n2026-09-11 00:00:10 10 sec: 100 operations; [INSERT: Count=100]\n"
    assert progress(load, status, "B")["phase"] == "load"
    transition = progress(load + "Run threads: 96\n", status, "B")
    assert transition["phase"] == "workload" and "operations" not in transition
    run = load + "Run threads: 96\n2026-09-11 00:00:10 0 sec: 0 operations;\n" + \
        "2026-09-11 00:00:20 10 sec: 10 operations; [READ: Count=9] [UPDATE: Count=1]\n"
    measured = progress(run, status, "B")
    assert measured["operations"] == 10 and measured["recent_ops_s"] == 1
    f = "Run threads: 96\n2026-09-11 00:00:10 10 sec: 15 operations; [READ: Count=10] [UPDATE: Count=5]\n" + \
        "2026-09-11 00:00:20 20 sec: 30 operations; [READ: Count=20] [UPDATE: Count=10]\n"
    measured = progress(f, status, "F")
    assert measured["operations"] == 20 and measured["percent"] == 100 and measured["recent_ops_s"] == 1
    assert measured["raw_heartbeat_operations"] == 30
    final = f + "Run runtime(sec): 20\nRun operations(ops): 20\nRun throughput(ops/sec): 1\n"
    exited = dict(status, state="EXITED", exit="0")
    assert progress(final, exited, "F")["phase"] == "complete"
    assert progress(final.replace("operations(ops): 20", "operations(ops): 19"), exited, "F")["phase"] == "exited_incomplete"
    class BytesPath:
        def open(self, mode):
            return io.BytesIO((f + "Run operations(ops): 2").encode())
    partial = progress(tail_text(BytesPath(), LOG_BYTES), exited, "F")
    assert partial["phase"] == "exited_incomplete" and partial["operations"] == 20
    age = {"sample_utc": "2026-09-11T00:00:00Z"}
    add_age(age, "sample_utc", iso_timestamp("2026-09-11T00:00:31Z"), 30)
    assert age["stale"] and age["age_s"] == 31
    assert errors("ROCKS_STATE background_errors=0\n")["matching_lines"] == 0
    assert errors("ROCKS_STATE background_errors=2\nFATAL failed\n")["matching_lines"] == 2
    for operation in ("READ", "UPDATE", "INSERT", "SCAN", "DELETE", "READ-MODIFY-WRITE"):
        for separator in ("-", "_"):
            label = operation + separator + "FAILED"
            assert errors(f"[{label}: Count=0 Avg=0]\n")["matching_lines"] == 0
            assert errors(f"[{label}: Count=2 Avg=1]\n")["matching_lines"] == 1
    assert errors("[READ-FAILED: Count=0] [UPDATE_FAILED: Count=1]\n")["matching_lines"] == 1
    for letter in "ABCDEF":
        launch = {"engine": "rocks", "workload_letter": letter, "records": "100", "operations": "20"}
        assert binding(dict(status, result_dir="/fixture"), launch, Path("/fixture")) == letter
    for invalid in (dict(launch, engine="axiom"), dict(launch, workload_letter="G"),
                    dict(launch, operations="21")):
        try:
            binding(dict(status, result_dir="/fixture"), invalid, Path("/fixture"))
        except ValueError:
            pass
        else:
            raise AssertionError("invalid launch binding accepted")
    class StatusPath:
        def open(self, mode):
            return io.BytesIO(b"state=RUNNING\nexit=1\nstate=EXITED\nexit=0\n")
    assert fields(StatusPath()) == {"state": "EXITED", "exit": "0"}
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
