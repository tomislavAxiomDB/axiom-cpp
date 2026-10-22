#!/usr/bin/env python3
"""Read-only phase-preserving summaries; no benchmark acceptance by this script."""
import json
import pathlib
import re
import sys


def kv(packet):
    text = (packet / "run.log").read_text()
    timing = (packet / "time.log").read_text()
    result = {"packet": str(packet), "kind": "kv", "phases": {}}
    for phase in ("Load", "Run"):
        fields = {}
        for name, pattern in (("seconds", "runtime\\(sec\\)"),
                              ("operations", "operations\\(ops\\)"),
                              ("ops_s", "throughput\\(ops/sec\\)"),
                              ("cleanup_seconds", "cleanup\\(sec\\)")):
            matches = re.findall(r"^" + phase + " " + pattern + r": ([0-9.e+-]+)$", text, re.M)
            if matches:
                fields[name] = float(matches[-1])
        result["phases"][phase.lower()] = fields
    result["effective_configuration"] = next(line for line in text.splitlines() if line.startswith("AXIOM_CONFIG "))
    progress = re.findall(r"^.*?(\d+) sec: (\d+) operations; (.*)$", text, re.M)
    result["final_latency_line"] = progress[-1][2] if progress else None
    result["peak_rss_kib"] = int(re.search(r"Maximum resident set size \(kbytes\): (\d+)", timing)[1])
    result["exit_status"] = int(re.search(r"Exit status: (\d+)", timing)[1])
    for tag in ("axiom-ycsb-read-failures", "axiom-scan", "axiom-routing-memory",
                "axiom-routing-fpr", "axiom-tiers", "axiom-storage", "axiom-wal-sync"):
        lines = [line for line in text.splitlines() if line.startswith("[" + tag + "] ")]
        if lines:
            if tag in ("axiom-scan", "axiom-tiers"):
                lines = [line for line in lines if "phase=foreground " in line] or lines
            result[tag] = dict(re.findall(r"([a-zA-Z0-9_]+)=([^ ]+)", lines[-1]))
    result["errors"] = re.findall(r"^.*(?:FATAL:|terminate called|Assertion .*failed|Segmentation fault).*$", text, re.M)
    return result


def relational(packet):
    events = [json.loads(line) for line in (packet / "diagnostic.jsonl").read_text().splitlines()]
    result = {"packet": str(packet), "kind": "relational",
              "phases": {}, "maintenance": {}, "validation": {}}
    samples = []
    for event in events:
        kind = event["event"]
        if kind == "config":
            result["effective_configuration"] = event["engine_config"]
            result["mixed_profile"] = event["mixed_profile"]
        elif kind == "phase":
            result["phases"][event["phase"]] = event
        elif kind == "maintenance":
            result["maintenance"][event["phase"]] = event
        elif kind == "validation":
            result["validation"][event["stage"]] = event
        elif kind == "resources":
            result["resources"] = event
        elif kind == "complete":
            result["complete"] = event
        elif kind == "mixed-sample":
            samples.append(event)
    phases = result["phases"].values()
    result["full_mixed_committed_s"] = sum(p["committed"] for p in phases) / sum(p["seconds"] for p in phases)
    if samples:
        result["sample_fields"] = list(samples[-1])
    return result


if __name__ == "__main__":
    mode = sys.argv[1]
    for argument in sys.argv[2:]:
        print(json.dumps((kv if mode == "kv" else relational)(pathlib.Path(argument)), indent=2))
