#!/usr/bin/env python3
"""Compare retained native telemetry over the same workload interval."""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent
start, end = map(float, sys.argv[1:3])
assert 0 <= start < end
paths = {"v12": ROOT / "relational-v12/priced-fusion",
         "v10": ROOT / "relational-v10/transfer-cohort"}
paths.update({name: pathlib.Path("/mnt/nvme1/axiom-postload-image.20261015/series27") / name
              for name in ("S2", "S3")})


def rows(path):
    result = []
    for line in path.read_text().splitlines():
        try:
            result.append(json.loads(line))
        except json.JSONDecodeError:
            pass
    return result


def commits(event):
    return sum(item["committed"] for stage in event["stages"] for item in stage.values())


report = {}
for name, path in paths.items():
    data = rows(path / "diagnostic.jsonl")
    origin = next(e["begin_monotonic_ns"] for e in data if e["event"] == "mixed-begin")
    samples = [e for e in data if e["event"] == "mixed-sample"]
    assert (samples[-1]["monotonic_ns"] - origin) / 1e9 >= end
    a, b = [min(samples, key=lambda e: abs(e["monotonic_ns"] - origin - t * 1e9))
            for t in (start, end)]
    seconds = (b["monotonic_ns"] - a["monotonic_ns"]) / 1e9
    count = commits(b) - commits(a)
    telemetry = rows(path / "telemetry/resource-samples.jsonl")
    x, y = [min(telemetry, key=lambda e: abs(e["monotonic_ns"] - t))
            for t in (a["monotonic_ns"], b["monotonic_ns"])]
    resource_seconds = (y["monotonic_ns"] - x["monotonic_ns"]) / 1e9
    cpu_seconds = (y["cpu_ticks"] - x["cpu_ticks"]) / y["clock_ticks_s"]
    disk = [v - u for u, v in zip(x["diskstats"]["nvme2n1"], y["diskstats"]["nvme2n1"])]
    report[name] = dict(
        workload_seconds=[(a["monotonic_ns"] - origin) / 1e9,
                          (b["monotonic_ns"] - origin) / 1e9],
        commits=count, commits_s=count / seconds,
        cpu_cores=cpu_seconds / resource_seconds, cpu_us_commit=cpu_seconds * 1e6 / count,
        process_read_bytes_commit=(b["process_read_bytes"] - a["process_read_bytes"]) / count,
        process_write_bytes_commit=(b["process_write_bytes"] - a["process_write_bytes"]) / count,
        physical_read_iops=disk[0] / resource_seconds,
        physical_write_iops=disk[4] / resource_seconds,
        read_MiB_s=disk[2] / 2048 / resource_seconds,
        write_MiB_s=disk[6] / 2048 / resource_seconds,
        device_timing="unavailable: retained timing counters have discontinuities")
    for kind in ("get", "scan"):
        n = b["read_service"][kind + "_device_ops"] - a["read_service"][kind + "_device_ops"]
        ns = b["read_service"][kind + "_device_ns"] - a["read_service"][kind + "_device_ns"]
        report[name][kind + "_scope_count"] = n
        report[name][kind + "_scope_us"] = ns / n / 1000 if n else None

print(json.dumps(dict(interval_seconds=[start, end], arms=report,
                     caveats=["v10 and v12 use the same series28 image and validated settings; independent concurrent request streams",
                              "S2/S3 are older scheduler-off historical targets using a different series27 image",
                              "scope timings are not pure device service",
                              "resource samples are nearest one-second observations",
                              "disk timing-counter discontinuities are not repaired by assuming wrap"]), indent=2))
