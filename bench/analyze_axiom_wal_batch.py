#!/usr/bin/env python3
import glob
import os
import re
import statistics
import sys


def read_status(path):
    values = {}
    with open(path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if "=" in line:
                key, value = line.rstrip("\n").split("=", 1)
                values[key] = value
    return values


def line_values(line):
    return dict(re.findall(r"([A-Za-z0-9_-]+)=([^\s]+)", line))


def time_values(path):
    values = {"cpu": 0.0, "system": 0.0, "rss": 0}
    patterns = {
        "cpu": r"Percent of CPU this job got:\s*([0-9.]+)%",
        "system": r"System time \(seconds\):\s*([0-9.]+)",
        "rss": r"Maximum resident set size \(kbytes\):\s*([0-9]+)",
    }
    with open(path, encoding="utf-8", errors="replace") as stream:
        text = stream.read()
    for name, pattern in patterns.items():
        match = re.search(pattern, text)
        if match:
            values[name] = float(match.group(1)) if name != "rss" else int(match.group(1))
    return values


def parse_run(status_path, suite):
    directory = os.path.dirname(status_path)
    arm = os.path.basename(directory)[len(suite) + 1:]
    status = read_status(status_path)
    record_count = int(re.search(r"load-(\d+)\.status$", status_path).group(1))
    foreground = float(status["foreground_seconds"])
    cleanup = float(status["cleanup_seconds"])
    log_path = os.path.join(directory, f"load-{record_count}.log")
    process = time_values(os.path.join(directory, f"load-{record_count}.time"))
    stalls = {}
    io = {}
    with open(log_path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if line.startswith("[axiom-write-stalls]"):
                stalls = line_values(line)
            elif line.startswith("[axiom-io-foreground]"):
                sample = line_values(line)
                io[sample["class"]] = sample
    if not stalls:
        raise RuntimeError(f"missing foreground stall record in {log_path}")
    wal_write = io.get("wal-wr", {"ops": "0", "bytes": "0", "busy_ns": "0"})
    wal_fsync = io.get("wal-fsync", {"ops": "0", "busy_ns": "0"})
    walring_ns = int(stalls["walring_ns"])
    walring_count = int(stalls["walring_count"])
    fsync_ops = int(wal_fsync["ops"])
    return {
        "arm": arm,
        "bytes": int(status["wal_max_bytes"]),
        "entries": int(status["wal_max_entries"]),
        "fg": foreground,
        "cleanup": cleanup,
        "raw": record_count / foreground,
        "settled": record_count / (foreground + cleanup),
        "cpu": process["cpu"],
        "system": process["system"],
        "rss": process["rss"],
        "wal_wait_threads": walring_ns / foreground / 1e9,
        "wal_wait_us": walring_ns / walring_count / 1000.0 if walring_count else 0.0,
        "wal_write_s": int(wal_write["ops"]) / foreground,
        "wal_mib_s": int(wal_write["bytes"]) / foreground / (1024 * 1024),
        "fsync_s": fsync_ops / foreground,
        "fsync_us": int(wal_fsync["busy_ns"]) / fsync_ops / 1000.0 if fsync_ops else 0.0,
    }


def mean(runs, predicate, field):
    values = [run[field] for run in runs if predicate(run)]
    return statistics.mean(values) if values else None


def delta(candidate, baseline):
    if candidate is None or baseline in (None, 0):
        return "missing"
    return f"{100.0 * (candidate / baseline - 1.0):+.2f}%"


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} SUITE_PREFIX")
    suite = sys.argv[1]
    paths = sorted(glob.glob(f"bench/results/{suite}-*/load-*.status"))
    complete = []
    for path in paths:
        status = read_status(path)
        if status.get("state") == "COMPLETE":
            complete.append(path)
        else:
            print(
                f"skipping {path}: state={status.get('state', 'missing')} "
                f"gate_failures={status.get('gate_failures', 'missing')}",
                file=sys.stderr,
            )
    if not complete:
        raise SystemExit(f"no COMPLETE results found for {suite}")
    runs = [parse_run(path, suite) for path in complete]
    print(
        f"{'arm':10} {'bytes':>8} {'entries':>7} {'fg_s':>7} {'clean_s':>7} "
        f"{'raw_ops/s':>11} {'settled':>11} {'cpu%':>6} {'sys_s':>7} "
        f"{'rss_KiB':>9} {'wal_thr':>7} {'wait_us':>8} {'wal_wr/s':>8} "
        f"{'fsync/s':>7} {'fsync_us':>9}"
    )
    for run in runs:
        print(
            f"{run['arm']:10} {run['bytes']:8d} {run['entries']:7d} "
            f"{run['fg']:7.2f} {run['cleanup']:7.2f} {run['raw']:11.0f} "
            f"{run['settled']:11.0f} {run['cpu']:6.0f} {run['system']:7.2f} "
            f"{run['rss']:9d} {run['wal_wait_threads']:7.2f} "
            f"{run['wal_wait_us']:8.1f} {run['wal_write_s']:8.1f} "
            f"{run['fsync_s']:7.1f} {run['fsync_us']:9.1f}"
        )

    is_base = lambda run: run["bytes"] == 65536 and run["entries"] == 1000
    is_batch = lambda run: run["bytes"] == 1048576 and run["entries"] == 16384
    print("\nmean 1 MiB batch deltas versus 64 KiB baseline")
    for field, label in (
        ("raw", "raw throughput"),
        ("settled", "settled throughput"),
        ("system", "system CPU seconds"),
        ("wal_wait_threads", "WAL wait threads"),
        ("wal_write_s", "WAL writes/sec"),
        ("fsync_us", "fsync latency"),
        ("rss", "maximum RSS"),
    ):
        baseline = mean(runs, is_base, field)
        candidate = mean(runs, is_batch, field)
        print(f"  {label:20} {baseline if baseline is not None else 'missing':>12} -> "
              f"{candidate if candidate is not None else 'missing':>12}  {delta(candidate, baseline)}")


if __name__ == "__main__":
    main()
