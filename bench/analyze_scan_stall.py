#!/usr/bin/env python3
"""Join scan counters, YCSB progress, device stats and commit phases by UTC.

Input is one run_ycsb_range_e.sh directory with AXIOM_PHASE_TRACE=1.
No database is opened. Device r_await is request-weighted, not an average of
averages. Application I/O latency is per wave, NOT per device request.
"""
import argparse
import bisect
import csv
import datetime as dt
import re
from pathlib import Path


def utc_seconds(text):
    return dt.datetime.fromisoformat(text).replace(tzinfo=dt.timezone.utc).timestamp()


def report(directory, device):
    progress, phases, scan_origin = [], [], None
    pattern = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations;")
    with (directory / "run.log").open() as source:
        for line in source:
            match = pattern.match(line)
            if match:
                progress.append((utc_seconds(match[1]), int(match[2]), int(match[3])))
                if "SCAN:" in line and scan_origin is None:
                    scan_origin = utc_seconds(match[1]) - int(match[2])
            if "[axiom-phase]" in line:
                fields = dict(re.findall(r"(\w+)=([^\s]+)", line.split("[axiom-phase]", 1)[1]))
                if all(key in fields for key in ("begin_unix_us", "end_unix_us", "elapsed_us", "phase", "subject")):
                    phases.append(fields)
    if scan_origin is None:
        print("No scan-phase progress yet.")
        return
    origin = scan_origin
    progress = [p for p in progress if abs(p[0] - p[1] - origin) <= 1]
    with (directory / "routing-samples.tsv.scans.tsv").open() as source:
        samples = list(csv.DictReader(source, delimiter="\t"))
    # A live writer can leave a partial last row; only complete snapshots count.
    samples = [s for s in samples if s.get("tiers") is not None]
    times = [int(s["unix_us"]) / 1e6 for s in samples]
    device_rows = []
    stamp, header = None, None
    with (directory / "iostat.log").open() as source:
        for line in source:
            words = line.split()
            if not words:
                continue
            if re.match(r"^\d{4}-\d\d-\d\dT", words[0]):
                stamp = dt.datetime.fromisoformat(words[0]).timestamp()
            elif words[0] == "Device":
                header = words
            elif words[0] == device and header and stamp:
                device_rows.append((stamp, dict(zip(header[1:], map(float, words[1:])))))

    def nearest(time):
        right = bisect.bisect_left(times, time)
        options = [i for i in (right - 1, right) if 0 <= i < len(times)]
        return min(options, key=lambda i: abs(times[i] - time))

    print("run_s tx/s scan/s runs/sc pages/sc decoded/sc waves/sc wave_us dev_r_MiB/s dev_w_MiB/s dev_r_await_ms dev_r_KiB tiers sample_end_s sample_span_s max_skew_s")
    for left, right in zip(progress, progress[1:]):
        a, b = nearest(left[0]), nearest(right[0])
        if a == b or times[b] <= times[a] or right[1] <= left[1]:
            continue
        elapsed = times[b] - times[a]

        def delta(key):
            return int(samples[b][key]) - int(samples[a][key])

        scans = delta("scans")
        waves = delta("scan_io_ops")
        if scans <= 0:
            continue
        devices = [row for time, row in device_rows if left[0] < time <= right[0]]
        requests = sum(row["r/s"] for row in devices)
        read_mb = sum(row["rMB/s"] for row in devices) / max(1, len(devices))
        write_mb = sum(row["wMB/s"] for row in devices) / max(1, len(devices))
        await_ms = sum(row["r/s"] * row["r_await"] for row in devices) / max(1, requests)
        read_kib = sum(row["r/s"] * row["rareq-sz"] for row in devices) / max(1, requests)
        txps = (right[2] - left[2]) / (right[1] - left[1])
        print(f"{right[1]:5d} {txps:8.0f} {scans/elapsed:8.0f} "
              f"{delta('runs')/scans:5.2f} {delta('pages')/scans:5.2f} "
              f"{delta('decoded')/scans:5.2f} {delta('waves')/scans:4.2f} "
              f"{delta('scan_io_ns')/max(1,waves)/1000:7.1f} "
              f"{read_mb:7.1f} {write_mb:7.1f} {await_ms:6.3f} {read_kib:5.1f} {samples[b]['tiers']} "
              f"{times[b]-origin:.3f} {elapsed:.3f} "
              f"{max(abs(times[a]-left[0]), abs(times[b]-right[0])):.3f}")
    print("\nLongest measured phases overlapping scan workload (nested intervals, DO NOT sum):")
    phases = [p for p in phases if int(p["end_unix_us"]) / 1e6 >= origin]
    for p in sorted(phases, key=lambda p: int(p["elapsed_us"]), reverse=True)[:20]:
        begin = int(p["begin_unix_us"]) / 1e6 - origin
        end = int(p["end_unix_us"]) / 1e6 - origin
        print(f"run={begin:.3f}..{end:.3f}s elapsed={int(p['elapsed_us'])/1e6:.6f}s "
              f"{p['phase']} {Path(p['subject']).name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--device", default="nvme1n1")
    args = parser.parse_args()
    report(args.directory, args.device)
