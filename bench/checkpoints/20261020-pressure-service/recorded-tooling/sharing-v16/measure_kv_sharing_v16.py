#!/usr/bin/env python3
"""Read process/device counters during the already-running workload."""
import datetime
import json
import os
from pathlib import Path
import time
import sys

root = Path(__file__).resolve().parent
version = sys.argv[1]
assert version in tuple("sharing-" + letter + "-v16" for letter in "abcdef")
packet = Path(json.loads((root / f"preparation-{version}.json").read_text())["kv"]["result_dir"])
identity_file = packet / "native-identity.json"
if not identity_file.exists():
    raise SystemExit
identity = json.loads(identity_file.read_text())
proc = Path("/proc") / str(identity["native_pid"])
try:
    fields = (proc / "stat").read_text().rsplit(")", 1)[1].split()
    assert fields[19] == identity["native_start_ticks"]
    io = dict((k, int(v)) for k, v in
              (line.split(": ", 1) for line in (proc / "io").read_text().splitlines()))
    status = dict(line.split(":", 1) for line in (proc / "status").read_text().splitlines())
    device = list(map(int, Path("/sys/class/block/nvme2n1/stat").read_text().split()))
except FileNotFoundError:
    raise SystemExit
sample = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
              monotonic=time.monotonic(), pid=identity["native_pid"],
              cpu_seconds=(int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK"),
              rss_kib=int(status["VmRSS"].split()[0]), peak_rss_kib=int(status["VmHWM"].split()[0]),
              threads=int(status["Threads"]), process_io=io,
              device_read_bytes=device[2] * 512, device_write_bytes=device[6] * 512,
              device_read_ios=device[0], device_write_ios=device[4], device_inflight=device[8])
history = packet / "resource-samples.jsonl"
previous = json.loads(history.read_text().splitlines()[-1]) if history.exists() else None
if previous and previous["pid"] == sample["pid"]:
    dt = sample["monotonic"] - previous["monotonic"]
    sample["interval"] = dict(seconds=dt, cpu_cores=(sample["cpu_seconds"] - previous["cpu_seconds"]) / dt,
                             device_read_mib_s=(sample["device_read_bytes"] - previous["device_read_bytes"]) / dt / 2**20,
                             device_write_mib_s=(sample["device_write_bytes"] - previous["device_write_bytes"]) / dt / 2**20,
                             device_read_iops=(sample["device_read_ios"] - previous["device_read_ios"]) / dt,
                             device_write_iops=(sample["device_write_ios"] - previous["device_write_ios"]) / dt)
with history.open("a") as out:
    out.write(json.dumps(sample) + "\n")
print(json.dumps(sample, indent=2))
