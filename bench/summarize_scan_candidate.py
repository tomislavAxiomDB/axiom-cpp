#!/usr/bin/env python3
"""Read existing E telemetry and print one bounded JSON snapshot; never writes.

Usage: python3 bench/summarize_scan_candidate.py RESULT_DIR [--window-seconds 60]
Only named telemetry files are read, using bounded tails; no database traversal,
subprocesses, live profiling, or service changes. A snapshot is not a liveness
or final correctness verdict. Independent telemetry windows are timestamped.
"""
import argparse
import csv
import json
import math
from datetime import datetime, timezone
from pathlib import Path
import re
import sys


HB = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;(.*)$")
SUMMARY = re.compile(r"^(Load|Run) (runtime\(sec\)|operations\(ops\)|throughput\(ops/sec\)|cleanup\(sec\)): ([0-9.eE+-]+)$")


def tail_text(path, limit):
    """Exclude incomplete first/last lines if seeking or racing an append."""
    with path.open("rb") as stream:
        stream.seek(0, 2)
        size = stream.tell()
        start = max(0, size - limit)
        stream.seek(start)
        data = stream.read(size - start)
    if start:
        data = data.partition(b"\n")[2]
    if data and not data.endswith(b"\n"):
        data = data.rpartition(b"\n")[0]
    return data.decode("utf-8", errors="replace")


def fields(path):
    return dict(line.split("=", 1) for line in tail_text(path, 65536).splitlines()
                if "=" in line)


def number(value):
    result = float(value)
    if not math.isfinite(result):
        raise ValueError("nonfinite number")
    return result


def integer(value):
    if not re.fullmatch(r"[0-9]+", value):
        raise ValueError("invalid nonnegative integer")
    return int(value)


def iso_timestamp(value):
    stamp = datetime.fromisoformat(value)
    if stamp.tzinfo is None:
        stamp = stamp.replace(tzinfo=timezone.utc)
    return stamp.timestamp()


def utc(seconds):
    return datetime.fromtimestamp(seconds, timezone.utc).isoformat()


def tsv_rows(path, limit=262144):
    with path.open("rb") as stream:
        header = stream.readline(65536).decode("utf-8").rstrip("\r\n").split("\t")
    if not header or len(header) != len(set(header)):
        raise ValueError("missing or duplicate TSV header")
    rows = []
    invalid = 0
    for values in csv.reader(tail_text(path, limit).splitlines(), delimiter="\t"):
        if values == header:
            continue
        if len(values) != len(header):
            invalid += 1
        else:
            rows.append(dict(zip(header, values)))
    return rows, invalid


def progress(text, status, sampled_scans):
    phase_hint = None
    heartbeats = []
    summaries = {}
    for line in text.splitlines():
        if line.startswith("Load threads:"):
            phase_hint = "load"
        elif line.startswith("Run threads:"):
            phase_hint = "workload"
        match = HB.fullmatch(line)
        if match:
            stamp, elapsed, count, metrics = match.groups()
            inferred = phase_hint
            if "[SCAN:" in metrics:
                inferred = "workload"
            elif "[INSERT:" in metrics and inferred is None:
                inferred = "load"
            heartbeats.append((inferred, stamp, int(elapsed), int(count)))
        match = SUMMARY.fullmatch(line)
        if match:
            prefix, metric, value = match.groups()
            summaries[f"{prefix.lower()}_{metric}"] = number(value)
    phase = phase_hint
    if heartbeats:
        phase = heartbeats[-1][0] or phase
    if sampled_scans > 0:
        phase = "workload"
    final_ops = summaries.get("run_operations(ops)")
    final_rate = summaries.get("run_throughput(ops/sec)")
    completed_work = final_ops is not None and final_rate is not None
    out = {"phase": ("complete" if status.get("exit") == "0" and completed_work else "exited")
           if status.get("state") == "EXITED" else
           "cleanup" if completed_work else phase or "unknown",
           "summaries": summaries}
    expected = integer(status["operations"] if phase == "workload" or completed_work else status["records"])
    if expected == 0:
        raise ValueError("expected operation count must be positive")
    if heartbeats:
        latest = heartbeats[-1]
        if phase == "workload" and latest[0] == "load":
            out["heartbeat_unavailable"] = "latest log heartbeat predates workload; counters already show scans"
        else:
            _, stamp, elapsed, count = latest
            out.update(heartbeat_utc=stamp.replace(" ", "T") + "Z", elapsed_s=elapsed,
                       operations=count, expected_operations=expected,
                       percent=100 * count / expected, cumulative_ops_s=count / elapsed if elapsed else None)
            if len(heartbeats) > 1:
                previous = heartbeats[-2]
                delta_s = elapsed - previous[2]
                if previous[0] == latest[0] and delta_s > 0 and count >= previous[3]:
                    out.update(recent_interval_s=delta_s, recent_ops_s=(count - previous[3]) / delta_s)
            for previous, current in reversed(list(zip(heartbeats, heartbeats[1:]))):
                if (current[0] == latest[0] == previous[0] and current[2] - previous[2] == 10
                        and current[3] >= previous[3]):
                    out.update(last_complete_10s_ops_s=(current[3] - previous[3]) / 10,
                               last_complete_10s_end_utc=current[1].replace(" ", "T") + "Z")
                    break
    if completed_work:
        out.update(operations=int(final_ops), expected_operations=expected,
                   percent=100 * final_ops / expected, cumulative_ops_s=final_rate,
                   elapsed_s=summaries.get("run_runtime(sec)"))
    return out


SCAN_KEYS = ("unix_us", "mono_us", "scans", "items", "runs", "pages", "decoded", "waves",
             "mem_cursors", "tail_records", "errors", "deferred_runs", "resumed_runs")
ADMISSION_COUNTERS = ("admission_requests", "admission_wait_ns", "admission_up", "admission_down")
ADMISSION_KEYS = ("admission_rate",) + ADMISSION_COUNTERS


def scan_window(rows, seconds):
    parsed = []
    invalid = 0
    invalid_admission = 0
    for row in rows:
        try:
            values = {key: integer(row[key]) for key in SCAN_KEYS}
            if parsed and values["mono_us"] <= parsed[-1]["mono_us"]:
                raise ValueError("non-increasing scan timestamp")
        except (KeyError, ValueError):
            invalid += 1
            continue
        # Older telemetry has no admission fields. Bad optional values must not
        # discard otherwise valid scan counters or silently become zero.
        for key in ADMISSION_KEYS:
            if key in row:
                try:
                    values[key] = integer(row[key])
                except ValueError:
                    invalid_admission += 1
        parsed.append(values)
    if not parsed:
        return {"unavailable": "no complete valid scan rows", "invalid_numeric_rows": invalid}, 0
    latest = parsed[-1]
    target = latest["mono_us"] - seconds * 1_000_000
    earlier = [row for row in parsed[:-1] if row["mono_us"] <= target]
    first = earlier[-1] if earlier else parsed[0]
    elapsed = (latest["mono_us"] - first["mono_us"]) / 1_000_000
    out = {"from_utc": utc(first["unix_us"] / 1e6), "to_utc": utc(latest["unix_us"] / 1e6),
           "window_s": elapsed, "total_scans": latest["scans"], "invalid_numeric_rows": invalid}
    if "admission_rate" in latest:
        # This field is an instantaneous requests/s gauge, never a delta.
        out["admission_rate"] = latest["admission_rate"]
    if invalid_admission:
        out["admission_invalid_numeric_values"] = invalid_admission
    delta = {key: latest[key] - first[key] for key in SCAN_KEYS if key not in ("unix_us", "mono_us")}
    if elapsed <= 0 or any(value < 0 for value in delta.values()):
        out["unavailable"] = "insufficient span or counters reset"
        return out, latest["scans"]
    scans = delta["scans"]
    out.update(scans=scans, scans_per_s=scans / elapsed, errors=delta["errors"])
    names = {"runs": "run_cursors", "decoded": "decoded_pages", "mem_cursors": "memtable_cursors"}
    for key, value in delta.items():
        if key != "scans":
            out[f"{names.get(key, key)}_per_scan"] = value / scans if scans else None
    admission_delta = {}
    admission_errors = []
    for key in ADMISSION_COUNTERS:
        if key not in first and key not in latest:
            continue
        if key not in first or key not in latest:
            admission_errors.append(f"{key}: missing valid window endpoint")
        elif latest[key] < first[key]:
            admission_errors.append(f"{key}: counter reset")
        else:
            admission_delta[key] = latest[key] - first[key]
    if admission_errors:
        out["admission_unavailable"] = admission_errors
    else:
        # Raw cumulative-counter deltas over the same window, not per-scan
        # ratios. Reserved delay sums concurrent requests, not wall-clock time.
        out.update(admission_delta)
    return out, latest["scans"]


def iostat_window(text, seconds, device):
    timestamp = None
    columns = []
    samples = []
    invalid = 0
    for line in text.splitlines():
        if re.fullmatch(r"\d{4}-\d\d-\d\dT\S+", line):
            try:
                timestamp = iso_timestamp(line)
            except ValueError:
                timestamp = None
        elif line.startswith("Device "):
            columns = line.split()
        elif line.startswith(device + " ") and timestamp is not None and columns:
            values = line.split()
            try:
                if len(values) != len(columns):
                    raise ValueError("incomplete device row")
                row = dict(zip(columns, values))
                stats = {key: number(row[key]) for key in ("r/s", "rMB/s", "wMB/s", "r_await", "aqu-sz", "d/s")}
                if any(value < 0 for value in stats.values()):
                    raise ValueError("negative device metric")
                samples.append((timestamp, stats))
            except (KeyError, ValueError):
                invalid += 1
    if len(samples) < 2:
        return {"unavailable": "fewer than two valid device rows", "invalid_rows": invalid}
    latest = samples[-1][0]
    rows = [(stamp, row) for (before, _), (stamp, row) in zip(samples, samples[1:])
            if stamp - before == 1 and stamp > latest - seconds]
    if not rows:
        return {"unavailable": "no consecutive one-second samples"}
    reads = sum(row["r/s"] for _, row in rows)
    avg = lambda key: sum(row[key] for _, row in rows) / len(rows)
    return {"source": "existing_1s_iostat", "from_utc": utc(rows[0][0] - 1), "to_utc": utc(latest),
            "sampled_seconds": len(rows), "invalid_rows": invalid,
            "read_GiB_s": avg("rMB/s") / 1024, "write_GiB_s": avg("wMB/s") / 1024,
            "device_read_iops": avg("r/s"), "queue_depth": avg("aqu-sz"), "discard_ops_s": avg("d/s"),
            "linux_read_await_us": sum(row["r/s"] * row["r_await"] * 1000 for _, row in rows) / reads if reads else None}


def snapshot(result, seconds):
    status = fields(result / "tracked-service.status")
    if status.get("result_dir") != str(result):
        raise ValueError("tracked status result_dir does not match requested path")
    launch = fields(result / "launch.env")
    if launch.get("workload_letter") != "E":
        raise ValueError("this analyzer expects workload E")
    now = datetime.now(timezone.utc).timestamp()
    out = {"captured_utc": utc(now), "result_dir": str(result), "unit": status.get("unit"),
           "child_state": status.get("state"), "tracked_exit": status.get("exit"),
           "service_pid": status.get("service_pid"), "ycsb_pid": status.get("ycsb_pid"), "warnings": []}
    scan_total = 0
    try:
        rows, invalid = tsv_rows(result / "routing-samples.tsv.scans.tsv")
        out["scan_window"], scan_total = scan_window(rows, seconds)
        out["scan_window"]["invalid_tsv_rows"] = invalid
        if "to_utc" in out["scan_window"]:
            out["scan_window"]["age_s"] = now - iso_timestamp(out["scan_window"]["to_utc"])
    except (OSError, ValueError, csv.Error) as error:
        out["scan_window"] = {"unavailable": str(error)}
    try:
        out["progress"] = progress(tail_text(result / "run.log", 8 * 1024 * 1024), status, scan_total)
        if "heartbeat_utc" in out["progress"]:
            out["progress"]["age_s"] = now - iso_timestamp(out["progress"]["heartbeat_utc"])
    except (OSError, ValueError, KeyError) as error:
        out["progress"] = {"unavailable": str(error)}
    try:
        rows, invalid = tsv_rows(result / "fast-rss-samples.tsv", 32768)
        for row in reversed(rows):
            try:
                stamp = integer(row["unix_us"]) / 1e6
                rss = integer(row["vmrss_kib"])
                hwm = integer(row["vmhwm_kib"])
                if row["pid"] != status.get("ycsb_pid") or rss > hwm:
                    raise ValueError("RSS row identity/value mismatch")
                out["memory"] = {"sample_utc": utc(stamp), "age_s": now - stamp,
                                 "rss_GiB": rss / 1048576, "hwm_GiB": hwm / 1048576,
                                 "invalid_rows_skipped": invalid}
                break
            except (KeyError, ValueError):
                invalid += 1
        else:
            out["memory"] = {"unavailable": "no valid RSS row", "invalid_rows_skipped": invalid}
    except (OSError, ValueError, csv.Error) as error:
        out["memory"] = {"unavailable": str(error)}
    try:
        out["io_window"] = iostat_window(tail_text(result / "iostat.log", 512 * 1024), seconds, "nvme1n1")
        if "to_utc" in out["io_window"]:
            out["io_window"]["age_s"] = now - iso_timestamp(out["io_window"]["to_utc"])
    except (OSError, ValueError) as error:
        out["io_window"] = {"unavailable": str(error)}
    out["notes"] = ["Run cursors include deferred cursors, not necessarily runs physically read.",
                    "Scan counters are cumulative snapshots; window may cross a phase boundary.",
                    "Optional admission_rate is the latest requests/s gauge; other admission fields are window deltas.",
                    "admission_wait_ns is aggregate reserved delay, not measured sleep or elapsed wall time.",
                    "I/O covers all host traffic and is not attributed to scan/compaction callers.",
                    "No liveness query: timestamps expose stale telemetry; sampled HWM is not final time-report HWM."]
    return out


def self_test():
    status = {"state": "RUNNING", "records": "100", "operations": "10"}
    text = "Load threads: 16\n2026-09-11 00:00:10 10 sec: 100 operations; [INSERT: Count=100]\nRun threads: 96\n2026-09-11 00:00:10 0 sec: 0 operations;\n2026-09-11 00:00:20 10 sec: 8 operations; [INSERT: Count=1] [SCAN: Count=7]\n"
    p = progress(text, status, 7)
    assert p["phase"] == "workload" and p["operations"] == 8 and p["recent_ops_s"] == 0.8
    first = {key: "0" for key in SCAN_KEYS}
    last = dict(first, unix_us="60000000", mono_us="60000000", scans="10", pages="25", waves="15", runs="40")
    result, _ = scan_window([first, last], 60)
    assert result["pages_per_scan"] == 2.5 and result["run_cursors_per_scan"] == 4
    assert not any(key in result for key in ADMISSION_KEYS)
    admission_first = dict(first, admission_rate="500000", admission_requests="100",
                           admission_wait_ns="9007199254740993", admission_up="3", admission_down="4")
    admission_last = dict(last, admission_rate="300000", admission_requests="160",
                          admission_wait_ns="9007199254741993", admission_up="5", admission_down="7")
    result, _ = scan_window([admission_first, admission_last], 60)
    assert result["admission_rate"] == 300000 and result["admission_requests"] == 60
    assert result["admission_wait_ns"] == 1000 and result["admission_up"] == 2 and result["admission_down"] == 3
    assert "admission_rate_per_scan" not in result and "admission_requests_per_scan" not in result
    result, _ = scan_window([admission_first, dict(admission_last, admission_up="1")], 60)
    assert result["admission_unavailable"] and "admission_requests" not in result and result["scans"] == 10
    result, _ = scan_window([first, admission_last], 60)
    assert result["admission_unavailable"] and result["admission_rate"] == 300000
    result, _ = scan_window([admission_first, dict(admission_last, admission_wait_ns="invalid")], 60)
    assert result["admission_invalid_numeric_values"] == 1 and result["admission_unavailable"]
    assert result["scans"] == 10
    result, _ = scan_window([admission_last], 60)
    assert result["unavailable"] and result["admission_rate"] == 300000 and "admission_wait_ns" not in result
    assert scan_window([last, dict(last, mono_us="120000000", scans="1")], 60)[0]["unavailable"]
    text = "2026-09-11T00:00:00+0000\nDevice r/s rMB/s wMB/s r_await aqu-sz d/s\nnvme1n1 10 1024 0 1 1 0\n2026-09-11T00:00:01+0000\nDevice r/s rMB/s wMB/s r_await aqu-sz d/s\nnvme1n1 20 2048 1024 2 2 0\n"
    io = iostat_window(text, 60, "nvme1n1")
    assert io["read_GiB_s"] == 2 and io["linux_read_await_us"] == 2000
    print(json.dumps({"self_test": "PASS"}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result_dir", nargs="?")
    parser.add_argument("--window-seconds", type=int, default=60)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if not args.result_dir or not 1 <= args.window_seconds <= 120:
        parser.error("provide RESULT_DIR and a window of 1–120 seconds")
    try:
        result = Path(args.result_dir).resolve(strict=True)
        print(json.dumps(snapshot(result, args.window_seconds), allow_nan=False, separators=(",", ":")))
    except (OSError, ValueError) as error:
        print(json.dumps({"error": str(error)}))
        sys.exit(1)


if __name__ == "__main__":
    main()
