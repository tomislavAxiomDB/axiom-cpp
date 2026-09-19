#!/usr/bin/env python3
"""Correlate an existing capture's clock window with benchmark telemetry.

Read-only analysis, not a sampler. Cumulative counters use only samples wholly
inside the requested window. Heartbeat throughput uses enclosed heartbeats;
it is not an invented exact operation count at perf's start/end boundaries.
"""
import argparse
import csv
import datetime
import json
import pathlib
import re

p = argparse.ArgumentParser()
p.add_argument("directory", type=pathlib.Path)
p.add_argument("--capture", help="Capture label, e.g. scan-main-fp")
p.add_argument("--start", type=float, help="Unix seconds")
p.add_argument("--end", type=float, help="Unix seconds")
a = p.parse_args()
if a.capture:
    meta = dict(line.split("=", 1) for line in
                (a.directory / (a.capture + ".meta")).read_text().splitlines()
                if "=" in line and " " not in line.split("=", 1)[0])
    lo, hi = int(meta["started_unix_us"]) / 1e6, int(meta["finished_unix_us"]) / 1e6
else:
    lo, hi = a.start, a.end
if lo is None or hi is None or hi <= lo:
    p.error("Supply a complete capture or increasing --start / --end")

def rows(name, clock, divisor):
    with (a.directory / name).open() as f:
        reader = csv.DictReader((line for line in f if not line.startswith("#")), delimiter="\t")
        out = []
        for r in reader:
            try:
                stamp = int(r[clock]) / divisor
            except (TypeError, ValueError, KeyError):
                continue
            if lo <= stamp <= hi:
                out.append(r)
        return out

cpu = rows("cpu-io-samples.tsv", "unix_us", 1e6)
scan = rows("routing-samples.tsv.scans.tsv", "unix_us", 1e6)
memory = rows("memory-samples.tsv", "unix_ms", 1e3)
routing = rows("routing-samples.tsv", "unix_ms", 1e3)
out = {"directory": str(a.directory.resolve()), "lo_unix_s": lo, "hi_unix_s": hi,
       "requested_seconds": hi-lo, "caveat": "Device counters are device-wide; this run holds the benchmark lock. Counter coverage is explicitly bounded by enclosed samples, not the full requested interval."}
if len(cpu) >= 2:
    x, y = cpu[0], cpu[-1]
    seconds = (int(y["unix_us"]) - int(x["unix_us"])) / 1e6
    delta = lambda k: int(y[k]) - int(x[k])
    user, system = delta("proc_user_ticks") / 100, delta("proc_system_ticks") / 100
    out["resources"] = {
        "sample_seconds": seconds, "samples": len(cpu), "cpu_user_seconds": user,
        "cpu_system_seconds": system, "cpu_cores": (user+system)/seconds,
        "read_GiB": delta("dev_read_sectors")*512/2**30,
        "write_GiB": delta("dev_write_sectors")*512/2**30,
        "read_GiB_s": delta("dev_read_sectors")*512/2**30/seconds,
        "write_GiB_s": delta("dev_write_sectors")*512/2**30/seconds,
        "reads": delta("dev_reads"), "writes": delta("dev_writes"),
        "device_weighted_queue": delta("dev_weighted_io_ms")/1000/seconds,
        "sampled_inflight_max": max(int(r["dev_inflight"]) for r in cpu),
    }
if len(scan) >= 2:
    x, y = scan[0], scan[-1]
    delta = lambda k: int(y[k]) - int(x[k])
    count = delta("scans")
    out["scans"] = {"sample_seconds": delta("unix_us")/1e6, "count": count,
                    "errors": delta("errors"), "tiers_first": x["tiers"], "tiers_last": y["tiers"]}
    if count:
        for k in ("items", "runs", "pages", "decoded", "waves", "mem_cursors", "tail_records"):
            out["scans"][k+"_per_scan"] = delta(k)/count
        for k in ("scan_io_ns", "admission_wait_ns", "scan_queue_ns"):
            out["scans"][k.replace("_ns", "_us_per_scan")] = delta(k)/1000/count
        out["scans"]["scan_io_us_per_wave"] = delta("scan_io_ns")/1000/max(1, delta("waves"))
    out["scans"]["admission_rate_first"] = x["admission_rate"]
    out["scans"]["admission_rate_last"] = y["admission_rate"]
if memory:
    out["memory"] = {
        "sampled_peak_RSS_GiB": max(int(r["vmrss_after_kib"]) for r in memory)/2**20,
        "routing_entries_last": memory[-1]["routing_entries"],
        "routing_bpe_last": memory[-1]["routing_bpe_physical"],
    }
if routing:
    out["fence_geometry"] = {
        "chunk_count_min": min(int(r["fence_chunks"]) for r in routing),
        "chunk_count_max": max(int(r["fence_chunks"]) for r in routing),
        "chunk_count_last": int(routing[-1]["fence_chunks"]),
        "chunk_struct_bytes_last": int(routing[-1]["fence_chunk_struct_bytes"]),
        "note": "Published live-image accounting; not measured DRAM traffic. Scan leases can span a metadata replacement."
    }

hb = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) ([0-9.]+) sec: (\d+) operations;")
phase = re.compile(r"begin_unix_us=(\d+) end_unix_us=(\d+).*?phase=(\S+) subject=(\S+)")
heartbeats = []
jobs = {}
stage = "load"
for line in (a.directory / "run.log").open():
    if line.startswith("Run threads:"):
        stage = "run"
    m = hb.match(line)
    if m:
        stamp = datetime.datetime.strptime(m[1], "%Y-%m-%d %H:%M:%S").replace(tzinfo=datetime.timezone.utc).timestamp()
        if lo <= stamp <= hi:
            heartbeats.append({"unix_s": stamp, "phase": stage, "elapsed_s": float(m[2]), "operations": int(m[3])})
    m = phase.search(line)
    if m:
        begin, end, name, subject = int(m[1])/1e6, int(m[2])/1e6, m[3], m[4]
        if name == "merge.producers.begin":
            jobs.setdefault(subject, []).append({"subject": subject, "begin": begin})
        elif subject in jobs and jobs[subject]:
            job = jobs[subject][-1]
            if name == "merge.producers.complete":
                job["producer_end"] = end
            elif name == "merge-retire-delete":
                job["retire_end"] = end
out["heartbeats"] = heartbeats
if len(heartbeats) >= 2 and heartbeats[0]["phase"] == heartbeats[-1]["phase"]:
    x, y = heartbeats[0], heartbeats[-1]
    seconds = y["elapsed_s"] - x["elapsed_s"]
    if seconds > 0:
        out["heartbeat_throughput"] = {"seconds": seconds, "operations": y["operations"]-x["operations"],
                                        "ops_s": (y["operations"]-x["operations"])/seconds}
out["overlapping_merges"] = []
for candidates in jobs.values():
    for job in candidates:
        end = job.get("retire_end", float("inf"))
        if job["begin"] < hi and end > lo:
            out["overlapping_merges"].append({**job, "overlap_seconds": min(end, hi)-max(job["begin"], lo)})
print(json.dumps(out, indent=2))
