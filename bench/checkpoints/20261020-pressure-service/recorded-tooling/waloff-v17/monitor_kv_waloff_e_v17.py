#!/usr/bin/env python3
"""Read-only progress plus the exact native identity for an already launched arm."""
import datetime
import hashlib
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent
version = sys.argv[1] if len(sys.argv) > 1 else "waloff-e-v17"
prep = json.loads((ROOT / f"preparation-{version}.json").read_text())
if prep["state"] != "KV_LAUNCHED":
    print(json.dumps({k: prep.get(k) for k in ("state", "current", "pid", "error")}))
    raise SystemExit
packet = pathlib.Path(prep["kv"]["result_dir"])
status = dict(line.split("=", 1) for line in
              (packet / "tracked-service.status").read_text().splitlines() if "=" in line)
result = dict(packet=str(packet), status=status,
              checked_utc=datetime.datetime.now(datetime.timezone.utc).isoformat())
for path in pathlib.Path("/proc").iterdir():
    if not path.name.isdecimal():
        continue
    try:
        argv = (path / "cmdline").read_bytes().split(b"\0")
        if status["state"] != "RUNNING" or b"-load" not in argv or argv[0] != str(packet / "ycsb").encode():
            continue
        # The measured child is owned by /usr/bin/time. Constructor preflight
        # runs the same argv under gdb and must never become the sampled PID.
        proc_fields = (path / 'stat').read_text().rsplit(')', 1)[1].split()
        parent = pathlib.Path('/proc') / proc_fields[1]
        if (parent / 'comm').read_text().strip() != 'time':
            continue
        if status['unit'] not in (path / 'cgroup').read_text():
            continue
        identity = dict(native_pid=int(path.name),
                        native_start_ticks=(path / "stat").read_text().rsplit(")", 1)[1].split()[19],
                        unit=status["unit"], service_pid=int(status["service_pid"]),
                        recorded_utc=result["checked_utc"],
                        source_manifest_sha256=hashlib.sha256(
                            (ROOT / "source-v17-manifest.json").read_bytes()).hexdigest(),
                        stop_authorization=None)
        if not (packet / "native-identity.json").exists():
            (packet / "native-identity.json").write_text(json.dumps(identity, indent=2) + "\n")
        result["native"] = identity
    except (FileNotFoundError, PermissionError, ProcessLookupError):
        pass
log = packet / "run.log"
if log.exists():
    text = log.read_text(errors="replace")
    load_end = text.rfind("Load throughput(ops/sec):")
    phase = "run" if load_end >= 0 else "load"
    part = text[load_end:] if load_end >= 0 else text
    samples = [(int(a), int(b)) for a, b in re.findall(r"\b(\d+) sec: (\d+) operations;", part)]
    if samples:
        seconds, count = samples[-1]
        progress = dict(phase=phase, seconds=seconds, operations=count,
                        cumulative_ops_s=count / seconds if seconds else None)
        if len(samples) > 1:
            prior_s, prior_n = samples[-2]
            if seconds > prior_s:
                progress["recent_ops_s"] = (count - prior_n) / (seconds - prior_s)
        result["progress"] = progress
    result["final_metrics"] = re.findall(r"^(?:Load|Run) (?:runtime\(sec\)|throughput\(ops/sec\)):.+$",
                                         text, re.MULTILINE)
    result["errors"] = re.findall(r"^.*(?:FATAL:|terminate called|Assertion .*failed|Segmentation fault).*$",
                                  text, re.MULTILINE)
print(json.dumps(result, indent=2))
