#!/usr/bin/env python3
"""Compact observation of the current ordered run; no launch or stop."""
import json
import re
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent
state = json.loads((root / "sharing-v16-status.json").read_text())
result = {k: state.get(k) for k in ("state", "current", "completed", "error")}
letter = state.get("current", "A").lower()
if (root / f"preparation-sharing-{letter}-v16.json").exists():
    detail = json.loads(subprocess.check_output(
        ["python3", "-B", str(root / f"monitor_kv_sharing_{letter}_v16.py")], text=True))
    if letter == "f" and detail.get("progress", {}).get("phase") == "run":
        # Each logical F operation calls Read exactly once. The status total
        # instead sums Read + Update and counts an RMW twice.
        log = (Path(detail["packet"]) / "run.log").read_text()
        run = log[log.rfind("Load throughput(ops/sec):"):]
        samples = []
        for seconds, calls, histograms in re.findall(
                r"^.*?(\d+) sec: (\d+) operations; (.*)$", run, re.M):
            read = re.search(r"\[READ: Count=(\d+)", histograms)
            if read:
                samples.append((int(seconds), int(read.group(1))))
        if samples:
            seconds, count = samples[-1]
            detail["raw_call_progress"] = detail["progress"]
            progress = dict(
                phase="run", seconds=seconds, operations=count,
                cumulative_ops_s=count / seconds if seconds else None,
                counter_scope="One Read per logical F operation; an in-progress RMW may still owe its Update.")
            if len(samples) > 1:
                previous_s, previous_n = samples[-2]
                if seconds > previous_s:
                    progress["recent_ops_s"] = (count - previous_n) / (seconds - previous_s)
            detail["progress"] = progress
    for key in ("checked_utc", "status", "native", "progress", "raw_call_progress", "final_metrics", "errors"):
        if key in detail:
            result[key] = detail[key]
    completion = root / f"completion-kv-sharing-{letter}-v16.json"
    if completion.exists():
        value = json.loads(completion.read_text())
        result["completion"] = {k: value.get(k) for k in ("state", "current", "error")}
print(json.dumps(result))
