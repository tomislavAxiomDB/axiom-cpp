#!/usr/bin/env python3
import glob
import os
import re
import statistics
import sys


def key_values(line):
    return dict(re.findall(r"([A-Za-z0-9_]+)=([^\s]+)", line))


def read_status(path):
    values = {}
    with open(path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if "=" in line:
                key, value = line.rstrip("\n").split("=", 1)
                values[key] = value
    return values


def read_time_cpu(path):
    with open(path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            match = re.search(r"Percent of CPU this job got:\s*([0-9.]+)%", line)
            if match:
                return float(match.group(1))
    return 0.0


def parse_run(status_path, suite):
    directory = os.path.dirname(status_path)
    arm = os.path.basename(directory)[len(suite) + 1:]
    status = read_status(status_path)
    record_count = int(re.search(r"load-(\d+)\.status$", status_path).group(1))
    foreground = float(status["foreground_seconds"])
    settled = float(status["settled_throughput_ops_s"])
    log_path = os.path.join(directory, f"load-{record_count}.log")
    time_path = os.path.join(directory, f"load-{record_count}.time")
    stalls = {}
    io = {}
    with open(log_path, encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if line.startswith("[axiom-write-stalls]"):
                stalls = key_values(line)
            elif line.startswith("[axiom-io-foreground]"):
                sample = key_values(line)
                io[sample["class"]] = sample
    if not stalls:
        raise RuntimeError(f"missing foreground stall record in {log_path}")

    def stall_threads(name):
        return int(stalls[f"{name}_ns"]) / (foreground * 1e9)

    walring_count = int(stalls["walring_count"])
    walring_ns = int(stalls["walring_ns"])
    fsync = io.get("wal-fsync", {"ops": "0", "busy_ns": "0"})
    walwrite = io.get("wal-wr", {"bytes": "0", "busy_ns": "0", "ops": "0"})
    fsync_ops = int(fsync["ops"])
    fsync_busy_ns = int(fsync["busy_ns"])
    return {
        "arm": arm,
        "wal": "off" if status.get("disable_wal") == "true" else "on",
        "ms": int(status.get("wal_fsync_ms", "0")),
        "measurement": status.get("measurement_type", "unknown"),
        "fg": foreground,
        "raw": record_count / foreground,
        "settled": settled,
        "cpu": read_time_cpu(time_path),
        "bp_thr": stall_threads("bp"),
        "set_thr": stall_threads("set"),
        "rot_thr": stall_threads("rot"),
        "wal_thr": walring_ns / (foreground * 1e9),
        "wal_wait_us": walring_ns / walring_count / 1000.0 if walring_count else 0.0,
        "fsync_s": fsync_ops / foreground,
        "fsync_us": fsync_busy_ns / fsync_ops / 1000.0 if fsync_ops else 0.0,
        "wal_mib_s": int(walwrite["bytes"]) / foreground / (1024 * 1024),
    }


def mean_for(runs, predicate, field):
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
    if not paths:
        raise SystemExit(f"no results found for {suite}")
    complete_paths = []
    for path in paths:
        status = read_status(path)
        if status.get("state") == "COMPLETE":
            complete_paths.append(path)
        else:
            print(
                f"skipping {path}: state={status.get('state', 'missing')} "
                f"gate_failures={status.get('gate_failures', 'missing')}",
                file=sys.stderr,
            )
    if not complete_paths:
        raise SystemExit(f"no COMPLETE results found for {suite}")
    runs = [parse_run(path, suite) for path in complete_paths]
    print(
        f"{'arm':12} {'wal':3} {'ms':>3} {'measure':12} {'fg_s':>7} "
        f"{'raw_ops/s':>11} {'settled':>11} {'cpu%':>6} {'wal_thr':>7} "
        f"{'wait_us':>8} {'fsync/s':>8} {'fsync_us':>9} {'wal_MiB/s':>9} "
        f"{'set_thr':>7} {'bp_thr':>7}"
    )
    for run in runs:
        print(
            f"{run['arm']:12} {run['wal']:3} {run['ms']:3d} "
            f"{run['measurement']:12} {run['fg']:7.2f} {run['raw']:11.0f} "
            f"{run['settled']:11.0f} {run['cpu']:6.0f} {run['wal_thr']:7.2f} "
            f"{run['wal_wait_us']:8.1f} {run['fsync_s']:8.1f} "
            f"{run['fsync_us']:9.1f} {run['wal_mib_s']:9.1f} "
            f"{run['set_thr']:7.2f} {run['bp_thr']:7.2f}"
        )

    is_hdr_wal = lambda run: run["wal"] == "on" and run["measurement"] == "hdrhistogram"
    base_raw = mean_for(runs, lambda run: is_hdr_wal(run) and run["ms"] == 5, "raw")
    fs50_raw = mean_for(runs, lambda run: is_hdr_wal(run) and run["ms"] == 50, "raw")
    nowal_raw = mean_for(runs, lambda run: run["wal"] == "off" and run["measurement"] == "hdrhistogram", "raw")
    nohist_raw = mean_for(
        runs,
        lambda run: run["wal"] == "on" and run["ms"] == 5 and run["measurement"] == "none",
        "raw",
    )
    base_wal_thr = mean_for(runs, lambda run: is_hdr_wal(run) and run["ms"] == 5, "wal_thr")
    fs50_wal_thr = mean_for(runs, lambda run: is_hdr_wal(run) and run["ms"] == 50, "wal_thr")
    print("\nmean raw-throughput deltas versus the two 5ms/HDR baseline arms")
    print(f"  50ms fsync:       {delta(fs50_raw, base_raw)}")
    print(f"  WAL disabled:     {delta(nowal_raw, base_raw)}")
    print(f"  no shared HDR:    {delta(nohist_raw, base_raw)}")
    if base_wal_thr is not None and fs50_wal_thr is not None:
        print(f"  WAL wait threads: {base_wal_thr:.2f} at 5ms -> {fs50_wal_thr:.2f} at 50ms")


if __name__ == "__main__":
    main()
