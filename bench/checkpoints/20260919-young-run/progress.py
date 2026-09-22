#!/usr/bin/env python3
"""Bounded, read-only progress for a tracked A--F candidate; no DB access."""
import datetime
import json
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent


def tail(path, size):
    if not path.exists():
        return ""
    with path.open("rb") as stream:
        begin = max(0, path.stat().st_size - size)
        stream.seek(begin)
        data = stream.read(size)
    if begin:
        data = data.partition(b"\n")[2]
    if data and not data.endswith(b"\n"):
        data = data.rpartition(b"\n")[0]
    return data.decode(errors="replace")


status = dict(line.split("=", 1) for line in
              (ROOT / "tracked-service.status").read_text().splitlines()
              if "=" in line)
data = tail(ROOT / "run.log", 4 * 1024 * 1024)
run_marker = data.rfind("\nRun threads:")
beats = []
for m in re.finditer(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;(.*)$", data, re.M):
    stamp, elapsed, count, details = m.groups()
    kind = "WORKLOAD" if "[SCAN:" in details or "[READ:" in details or "[UPDATE:" in details or (run_marker >= 0 and m.start() > run_marker) else "LOAD"
    calls = int(count)
    if status.get("workload_letter") == "F" and kind == "WORKLOAD":
        # Every F transaction performs exactly one read. The reporter's total
        # also includes the update half of RMW transactions; it is not txn count.
        read_count = re.search(r"\[READ: Count=(\d+)\b", details)
        if read_count is None:
            continue
        count = read_count[1]
    beats.append({"utc": stamp, "seconds": int(elapsed),
                  "operations": int(count), "operation_calls": calls,
                  "kind": kind})
report = {"utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
          "state": status.get("state"), "result": str(ROOT),
          "ycsb_pid": status.get("ycsb_pid")}
if beats:
    last = beats[-1].copy()
    if last["seconds"]:
        last["cumulative_ops_s"] = last["operations"] / last["seconds"]
    recent = [b for b in beats if b["kind"] == last["kind"] and
              last["seconds"] - 60 <= b["seconds"] <= last["seconds"]]
    if len(recent) > 1 and recent[0]["seconds"] < last["seconds"]:
        seconds = last["seconds"] - recent[0]["seconds"]
        last["recent_seconds"] = seconds
        last["recent_ops_s"] = (last["operations"] - recent[0]["operations"]) / seconds
    report["progress"] = last
report["phase_metrics_in_tail"] = dict(re.findall(
    r"^((?:Load|Run) (?:runtime\(sec\)|throughput\(ops/sec\)|operations\(ops\)|cleanup\(sec\))):\s*(\S+)$", data, re.M))

path = ROOT / "cpu-io-samples.tsv"
if not path.exists():
    print(json.dumps(report, indent=2))
    raise SystemExit(0)
with path.open() as stream:
    metadata = stream.readline()
    columns = stream.readline().rstrip().split("\t")
rows = [dict(zip(columns, row)) for line in tail(path, 128 * 1024).splitlines()
        if len(row := line.split("\t")) == len(columns) and row[0].isdigit()]
if len(rows) > 1:
    last = rows[-1]
    recent = [r for r in rows if int(r["unix_us"]) >= int(last["unix_us"]) - 60_000_000]
    first = recent[0]
    seconds = (int(last["unix_us"]) - int(first["unix_us"])) / 1e6
    hz = int(re.search(r"clk_tck=(\d+)", metadata)[1])
    page = int(re.search(r"page_bytes=(\d+)", metadata)[1])
    delta = lambda key: int(last[key]) - int(first[key])
    if seconds > 0:
        report["resources_recent"] = {
            "seconds": seconds,
            "process_cpu_cores": (delta("proc_user_ticks") + delta("proc_system_ticks")) / hz / seconds,
            "process_user_cores": delta("proc_user_ticks") / hz / seconds,
            "process_system_cores": delta("proc_system_ticks") / hz / seconds,
            "read_iops": delta("dev_reads") / seconds,
            "write_iops": delta("dev_writes") / seconds,
            "read_MiB_s": delta("dev_read_sectors") / 2048 / seconds,
            "write_MiB_s": delta("dev_write_sectors") / 2048 / seconds,
            "rss_GiB": int(last["proc_rss_pages"]) * page / 2**30}
print(json.dumps(report, indent=2))
