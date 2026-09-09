#!/usr/bin/env python3
"""Join existing observational logs by UTC time; never touch the database.

The one-second samples cannot prove the absence of shorter stalls. Low I/O is
a screening category, not a claim that mixed read/write bandwidth is available.
"""
import argparse
import csv
import datetime as dt
import re
from pathlib import Path


def fields(line):
    return dict(re.findall(r"([a-z_]+)=([^\s]+)", line))


def utc(value):
    return dt.datetime.fromisoformat(value).replace(tzinfo=dt.timezone.utc).timestamp()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--csv", type=Path)
    parser.add_argument("--since-load-sec", type=float, default=0)
    parser.add_argument("--subsecond", action="store_true",
                        help="join optional io-cpu-subsecond.tsv instead of one-second iostat")
    args = parser.parse_args()
    status = fields((args.run / "tracked-service.status").read_text())
    profile = Path(status["profile_dir"])
    meta = fields((profile / "profile.meta").read_text())
    progress, phases, pending = [], [], {}
    load_runtime = None
    for line in (args.run / "run.log").read_text().splitlines():
        match = re.match(r"(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec: (\d+) operations", line)
        if match and load_runtime is None:
            progress.append((utc(match[1]), int(match[2]), int(match[3])))
        if line.startswith("Load runtime(sec):"):
            load_runtime = float(line.split(":", 1)[1])
        if line.startswith("[axiom-phase]"):
            mark = fields(line)
            phase, subject = mark["phase"], mark["subject"]
            end = int(mark["end_unix_us"]) / 1e6
            if phase.endswith(".begin"):
                pending[(phase.removesuffix(".begin"), subject)] = end
            elif phase.endswith(".complete"):
                name = phase.removesuffix(".complete")
                start = pending.pop((name, subject), int(mark["begin_unix_us"]) / 1e6)
                phases.append((start, end, name, subject))
    if not progress:
        raise SystemExit("No load progress yet")
    load_start = progress[0][0] - progress[0][1]
    load_end = load_start + load_runtime if load_runtime is not None else float("inf")
    phases.extend((start, float("inf"), name, subject)
                  for (name, subject), start in pending.items())
    cpu = {}
    for line in (profile / "pidstat.tsv").read_text().splitlines():
        row = line.split()
        if len(row) >= 18 and row[0].isdigit() and row[2] == status["ycsb_pid"] and row[3] == "-":
            cpu[int(row[0])] = {"user_cores": float(row[4]) / 100,
                                "system_cores": float(row[5]) / 100,
                                "cpu_cores": float(row[8]) / 100}
    counter_origin = int(meta["started_unix_ns"]) / 1e9
    counters = {}
    counter_file = profile / "counters.tsv"
    for line in (counter_file.read_text().splitlines() if counter_file.exists() else []):
        row = line.split("\t")
        if len(row) < 4:
            continue
        try:
            second = round(counter_origin + float(row[0]))
            value = float(row[1])
        except ValueError:
            continue
        counters.setdefault(second, {})[row[3]] = value
    rows, timestamp = [], None
    disk_samples = []
    for line in (args.run / "iostat.log").read_text().splitlines():
        if re.match(r"^\d{4}-\d\d-\d\dT", line):
            timestamp = utc(line.strip())
        elif line.startswith("nvme1n1 ") and timestamp is not None:
            if timestamp <= load_start + args.since_load_sec or timestamp > load_end:
                continue
            disk = line.split()
            row = {"utc": dt.datetime.fromtimestamp(timestamp, dt.timezone.utc).isoformat(),
                   "load_sec": round(timestamp - load_start, 3),
                   "read_MiB_s": float(disk[2]), "write_MiB_s": float(disk[8]),
                   "queue_depth": float(disk[21]), "util_percent": float(disk[22])}
            row["interval_sec"] = 1.0
            disk_samples.append((timestamp, row))
    if args.subsecond:
        disk_samples = []
        with (profile / "io-cpu-subsecond.tsv").open() as source:
            for sample in csv.DictReader(source, delimiter="\t"):
                if sample["sample_valid"] != "1":
                    continue
                timestamp = int(sample["unix_ns"]) / 1e9
                interval = float(sample["interval_ms"]) / 1000
                # Require the entire interval to be inside the selected load.
                if timestamp - interval < load_start + args.since_load_sec or timestamp > load_end:
                    continue
                row = {key: float(sample[key]) for key in (
                    "read_MiB_s", "write_MiB_s", "queue_depth", "util_percent",
                    "user_cores", "system_cores", "cpu_cores")}
                row.update(utc=dt.datetime.fromtimestamp(timestamp, dt.timezone.utc).isoformat(),
                           load_sec=round(timestamp - load_start, 6), interval_sec=interval)
                disk_samples.append((timestamp, row))
    for timestamp, row in disk_samples:
        if not args.subsecond:
            row.update(cpu.get(int(timestamp), {"user_cores": "", "system_cores": "", "cpu_cores": ""}))
        # One-second perf counters must not be presented as subsecond samples.
        hardware = {} if args.subsecond else counters.get(int(timestamp), {})
        cycles, instructions = hardware.get("cycles", 0), hardware.get("instructions", 0)
        row["ipc"] = round(instructions / cycles, 3) if cycles else ""
        row["cycles"] = cycles
        row["instructions"] = instructions
        for name, label in (("merge.producers", "producer_subjects"), ("route.drain", "drain_subjects"), ("trl.rela", "width_subjects")):
            row[label] = ",".join(subject for start, end, phase, subject in phases
                                   if phase == name and start < timestamp and end > timestamp - row["interval_sec"])
        bandwidth = row["read_MiB_s"] + row["write_MiB_s"]
        row["near_idle"] = int(bandwidth < 64 and row["queue_depth"] < 1 and row["util_percent"] < 20)
        row["low_io"] = int(bandwidth < 512 and row["queue_depth"] < 4 and row["util_percent"] < 80)
        rows.append(row)
    if not rows:
        raise SystemExit("No joined disk samples yet")
    if args.csv:
        with args.csv.open("w", newline="") as output:
            writer = csv.DictWriter(output, fieldnames=rows[0])
            writer.writeheader()
            writer.writerows(rows)
    sample_seconds = sum(row["interval_sec"] for row in rows)
    print(f"Samples: {len(rows)}, load seconds {rows[0]['load_sec']}..{rows[-1]['load_sec']}; UTC join, mean interval {sample_seconds/len(rows):.3f} s")
    print("Near idle: R+W <64 MiB/s, queue <1, util <20%. Low I/O: R+W <512 MiB/s, queue <4, util <80%.")
    for category in ("near_idle", "low_io"):
        selected = [row for row in rows if row[category]]
        windows, window = [], []
        for row in rows:
            if row[category] and (not window or row["load_sec"] - row["interval_sec"] <= window[-1]["load_sec"] + 0.001):
                window.append(row)
            else:
                if window:
                    windows.append(window)
                window = [row] if row[category] else []
        if window:
            windows.append(window)
        selected_seconds = sum(row["interval_sec"] for row in selected)
        print(f"{category}: {len(selected)} samples, {selected_seconds:.3f}/{sample_seconds:.3f} seconds ({100*selected_seconds/sample_seconds:.1f}%)")
        for window in sorted(windows, key=lambda w: sum(row["interval_sec"] for row in w), reverse=True)[:6]:
            mean = lambda key: sum(row[key] * row["interval_sec"] for row in window if row[key] != "") / max(1e-9, sum(row["interval_sec"] for row in window if row[key] != ""))
            producers = sorted({subject for row in window for subject in row["producer_subjects"].split(",") if subject})
            drains = sorted({subject for row in window for subject in row["drain_subjects"].split(",") if subject})
            widths = sorted({subject for row in window for subject in row["width_subjects"].split(",") if subject})
            ipc = f"{mean('ipc'):.2f}" if any(row['ipc'] != "" for row in window) else "N/A"
            print(f"  {window[0]['utc']} / load {window[0]['load_sec']-window[0]['interval_sec']:.3f}..{window[-1]['load_sec']:.3f}s: {len(window)} samples, R/W {mean('read_MiB_s'):.0f}/{mean('write_MiB_s'):.0f} MiB/s, CPU {mean('cpu_cores'):.1f} cores, IPC {ipc}, producers={','.join(producers) or '-'}, drains={','.join(drains) or '-'}, width_rewrites={','.join(widths) or '-'}")
    valid = [row for row in rows if row["cpu_cores"] != ""]
    if valid:
        mean = lambda key: sum(row[key] * row['interval_sec'] for row in valid) / sum(row['interval_sec'] for row in valid)
        print(f"Average process CPU: {mean('cpu_cores'):.2f} cores; user/system {mean('user_cores'):.2f}/{mean('system_cores'):.2f}")
    print("Zero hardware cache counters are unavailable measurements, not zero misses.")


if __name__ == "__main__":
    main()
