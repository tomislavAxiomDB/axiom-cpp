#!/usr/bin/env python3
"""Check this feature qualification, without labeling elastic cache as 64KiB-only."""
import csv
import json
import math
import pathlib
import re
import sys

def require(ok, message):
    if not ok:
        raise ValueError(message)

def fields(line):
    return dict(re.findall(r"([A-Za-z_]+)=([^\s]+)", line))

def verify(root):
    lines = (root / "run.log").read_text().splitlines()
    text = "\n".join(lines)
    require(not re.search(r"FATAL:|terminate called|Assertion .*failed|Segmentation fault|maintenance stopped", text), "fatal diagnostic")
    metrics = {}
    for phase, count, threads in (("Load", 10000000, 16), ("Run", 20000000, 96)):
        for key in ("threads", "operations(ops)", "runtime(sec)", "throughput(ops/sec)"):
            label = phase + " " + key
            values = re.findall(r"^" + re.escape(label) + r": ([0-9.e+]+)$", text, re.M)
            require(len(values) == 1, "missing/duplicate " + label)
            metrics[label] = float(values[0])
            require(math.isfinite(metrics[label]) and metrics[label] > 0, label)
        require(metrics[phase + " operations(ops)"] == count, "operation count")
        require(metrics[phase + " threads"] == threads, "clients")
        require(abs(metrics[phase + " throughput(ops/sec)"] * metrics[phase + " runtime(sec)"] / count - 1) < .0001, "throughput arithmetic")
    for op, n in re.findall(r"\[([A-Z_-]+): Count=(\d+)", text):
        require(not op.endswith(("_FAILED", "-FAILED")) or int(n) == 0, "failed operations")
    require(re.search(r"10000000 operations; \[INSERT: Count=10000000\b", text), "load histogram")
    require(re.search(r"20000000 operations; \[READ: Count=20000000\b", text), "read histogram")
    failures = [fields(line) for line in lines if line.startswith("[axiom-ycsb-read-failures]")]
    require(failures and all(all(f.get(k) == "0" for k in ("not_found", "get_error", "decode_error")) for f in failures), "read errors")
    cache = [fields(line) for line in lines if line.startswith("[axiom-cache] phase=foreground ")]
    require(len(cache) == 1, "cache telemetry")
    c = cache[0]
    require(c["floor_bytes"] == "65536" and int(c["elastic_bytes"]) > 0 and int(c["hits"]) > 0, "floor/elastic/hits")
    require("[config] page_cache_share_pipeline=1" in text, "sharing config missing")
    samples = 0
    peak_loan = 0
    with (root / "memory-samples.tsv").open() as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            require(None not in row, "ragged memory telemetry")
            loan = int(row["cache_pipeline_reserved_now"])
            require(int(row["memtable_reserved_now"]) + loan <= int(row["memtable_reservation_limit"]), "joint bound")
            peak_loan = max(peak_loan, loan)
            samples += 1
    require(samples > 2 and peak_loan > 0, "no live borrowing samples")
    require(loan == 0, "terminal sample retained borrowed storage")
    cleanup = re.findall(r"^Run cleanup\(sec\): ([0-9.e+]+)$", text, re.M)
    require(len(cleanup) == 1 and math.isfinite(float(cleanup[0])), "cleanup")
    require(re.findall(r"Exit status: (\d+)", (root / "time.log").read_text()) == ["0"], "native exit")
    return dict(validation="PASS", qualification_only=True, metrics=metrics,
                cleanup_seconds=float(cleanup[0]), cache=c,
                sampled_peak_loan_bytes=peak_loan, samples=samples)

if __name__ == "__main__":
    print(json.dumps(verify(pathlib.Path(sys.argv[1])), indent=2))
