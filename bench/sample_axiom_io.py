#!/usr/bin/env python3
"""Read-only subsecond disk/process counters, bound to one process lifetime.

No stacks, smaps, per-thread walks, subprocesses, or DB access in the sample
loop. Device counters cover the whole device, not just this process. Rates use
actual monotonic intervals; endpoint in-flight I/O is not an interval average.
Kernel field definitions: https://docs.kernel.org/admin-guide/iostats.html
"""
import argparse
import csv
import os
import re
import time
from pathlib import Path


def process_counters(text):
    # comm can contain spaces and ')'; all following stat fields are numeric
    # except state. Fields 14/15 are process CPU ticks and 22 is start time.
    row = text.rsplit(") ", 1)[1].split()
    return int(row[19]), int(row[11]), int(row[12])


def interval_rates(before, after, elapsed_ns, ticks_per_second):
    if elapsed_ns <= 0:
        raise ValueError("non-positive sample interval")
    # Gauge field 9 is deliberately excluded from the monotonicity check.
    indices = (0, 2, 3, 4, 6, 7, 9, 10)
    delta = {index: after["disk"][index] - before["disk"][index]
             for index in indices}
    user = after["user"] - before["user"]
    system = after["system"] - before["system"]
    if any(value < 0 for value in delta.values()) or user < 0 or system < 0:
        return None  # Counter reset/wrap/inconsistent snapshot: no fake rates.
    seconds = elapsed_ns / 1e9
    return {
        "read_MiB_s": delta[2] * 512 / (1024 * 1024 * seconds),
        "write_MiB_s": delta[6] * 512 / (1024 * 1024 * seconds),
        "read_iops": delta[0] / seconds,
        "write_iops": delta[4] / seconds,
        "queue_depth": delta[10] / (seconds * 1000),
        "util_percent": delta[9] / (seconds * 10),
        "user_cores": user / (ticks_per_second * seconds),
        "system_cores": system / (ticks_per_second * seconds),
        "cpu_cores": (user + system) / (ticks_per_second * seconds),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int)
    parser.add_argument("output", type=Path)
    parser.add_argument("--start-ticks", type=int, required=True)
    parser.add_argument("--device", default="nvme1n1")
    parser.add_argument("--interval-ms", type=int, default=250)
    parser.add_argument("--duration-sec", type=float, default=0,
                        help="0 follows the bound process until exit")
    args = parser.parse_args()
    if args.pid <= 0 or not 100 <= args.interval_ms <= 1000:
        parser.error("positive PID and interval 100..1000 ms required")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", args.device) or args.duration_sec < 0:
        parser.error("invalid device name or duration")
    disk_path = Path("/sys/class/block") / args.device / "stat"
    proc_path = Path("/proc") / str(args.pid) / "stat"
    ticks = os.sysconf("SC_CLK_TCK")
    interval_ns = args.interval_ms * 1_000_000
    origin = time.monotonic_ns()
    previous, deadline = None, origin
    cpu_begin = time.process_time_ns()
    captured = 0
    rate_names = ("read_MiB_s", "write_MiB_s", "read_iops", "write_iops",
                  "queue_depth", "util_percent", "user_cores", "system_cores",
                  "cpu_cores")
    columns = ("unix_ns", "mono_ns", "interval_ms", "capture_us", "pid",
               "start_ticks", "device", "in_flight", "sample_valid",
               "sampler_cpu_ms", *rate_names, "user_ticks", "system_ticks",
               "disk_counters")
    # Refuse overwrites; completed and interrupted traces remain reviewable.
    with args.output.open("x", buffering=1) as output:
        writer = csv.DictWriter(output, fieldnames=columns, delimiter="\t")
        writer.writeheader()
        while True:
            capture_begin = time.monotonic_ns()
            if args.duration_sec and capture_begin - origin >= args.duration_sec * 1e9:
                break
            try:
                start, user, system = process_counters(proc_path.read_text())
            except (FileNotFoundError, ProcessLookupError):
                break
            if start != args.start_ticks:
                break  # PID reuse is not the original benchmark.
            disk = tuple(map(int, disk_path.read_text().split()))
            if len(disk) < 11:
                raise ValueError("disk statistics contain fewer than 11 fields")
            unix_ns, mono_ns = time.time_ns(), time.monotonic_ns()
            current = {"disk": disk, "user": user, "system": system, "mono_ns": mono_ns}
            elapsed = mono_ns - previous["mono_ns"] if previous is not None else 0
            rates = interval_rates(previous, current, elapsed, ticks) if previous else None
            row = {"unix_ns": unix_ns, "mono_ns": mono_ns,
                   "interval_ms": elapsed / 1e6,
                   "capture_us": (mono_ns - capture_begin) / 1000,
                   "pid": args.pid, "start_ticks": start, "device": args.device,
                   "in_flight": disk[8], "sample_valid": int(rates is not None),
                   "sampler_cpu_ms": (time.process_time_ns() - cpu_begin) / 1e6,
                   "user_ticks": user, "system_ticks": system,
                   "disk_counters": " ".join(map(str, disk))}
            row.update(rates or dict.fromkeys(rate_names, ""))
            writer.writerow(row)
            previous = current
            captured += 1
            # Keep deadlines on a fixed monotonic schedule. If preempted, skip
            # missed deadlines rather than burst-polling to catch up.
            deadline += interval_ns
            now = time.monotonic_ns()
            if deadline <= now:
                deadline += ((now - deadline) // interval_ns + 1) * interval_ns
            time.sleep(max(0, deadline - now) / 1e9)
    print(f"samples={captured} interval_ms={args.interval_ms} "
          f"sampler_cpu_ms={(time.process_time_ns() - cpu_begin) / 1e6:.3f}")


if __name__ == "__main__":
    main()
