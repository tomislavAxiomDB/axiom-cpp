#!/usr/bin/env python3
"""Integrate existing 250ms samples; never open or alter a database.

Sample rates are interval averages, not sub-interval observations. Clip them at
phase boundaries without multiplying time when phases overlap. Completed trace
records carry their own begin/end times: bucket IDs need not be globally unique.
Default load bounds use the memory-ledger epoch plus reported load runtime;
--start/--end override that approximate boundary with explicit UTC seconds.
--flush-phases subdivides otherwise-unclassified time using flush trace marks;
priority is classification only, not exclusive ownership of sampled CPU or I/O.
"""
import argparse
import csv
import json
import re
from collections import defaultdict
from decimal import Decimal
from pathlib import Path

NS = 10**9
PRIORITY = ("producer", "drain", "metadata", "retirement", "trl.rela", "none")
FLUSH_PRIORITY = ("flush.produce", "flush.route", "flush.sort",
                  "flush.prepare-route", "flush.prepare", "flush.commit")
PHASES = {"merge.producers.complete": "producer",
          "route.drain.complete": "drain", "merge-metadata": "metadata",
          "merge-retire-delete": "retirement", "trl.rela.complete": "trl.rela"}
PHASE_RECORD = re.compile(
    r"\[axiom-phase\]\s+begin_unix_us=(\d+)\s+end_unix_us=(\d+)"
    r"\s+end_mono_us=(\d+)\s+elapsed_us=(\d+)\s+phase=(\S+)"
    r"\s+subject=(\S+)\s+bytes=(\d+)")


def read_phases(log, phase_names):
    # Concurrent diagnostics may prefix or adjoin an otherwise complete trace
    # record. Match the full ordered record, not its position on a log line;
    # never reconstruct timestamps from incomplete/interrupted records.
    return [(int(match[1])*1000, int(match[2])*1000, phase_names[match[5]])
            for match in PHASE_RECORD.finditer(log) if match[5] in phase_names]


def ns(seconds):
    return int(Decimal(str(seconds)) * NS)


def pieces(begin, end, phases, priority=PRIORITY):
    """Disjoint, half-open pieces with deterministic overlap priority."""
    active = [(a, b, kind) for a, b, kind in phases if a < end and b > begin]
    cuts = sorted({begin, end} | {max(begin, a) for a, _, _ in active}
                  | {min(end, b) for _, b, _ in active})
    for a, b in zip(cuts, cuts[1:]):
        kinds = {kind for lo, hi, kind in active if lo < b and hi > a}
        yield a, b, next(kind for kind in priority if kind == "none" or kind in kinds)


def self_test():
    record = ("[axiom-phase] begin_unix_us=2 end_unix_us=6 end_mono_us=8 "
              "elapsed_us=4 phase=flush.route subject=bucket-1 bytes=12")
    assert read_phases("other diagnostic " + record + record + "\n" +
                       "[axiom-phase] begin_unix_us=9 end_unix_us=12",
                       {"flush.route": "flush.route"}) == [
                           (2000, 6000, "flush.route"),
                           (2000, 6000, "flush.route")]
    assert read_phases(record, PHASES) == []
    phases = [(2, 6, "drain"), (4, 8, "producer"), (8, 12, "metadata")]
    assert list(pieces(3, 10, phases)) == [
        (3, 4, "drain"), (4, 6, "producer"), (6, 8, "producer"),
        (8, 10, "metadata")]
    assert sum(b-a for a, b, _ in pieces(3, 10, phases)) == 7
    assert list(pieces(12, 15, phases)) == [(12, 15, "none")]
    assert list(pieces(5, 5, phases)) == []
    # Multiple overlapping instances, including reused subjects, count once.
    assert sum(b-a for a, b, _ in pieces(0, 10, [(0, 10, "producer")] * 3)) == 10
    assert ns("1789036364.770208") == 1789036364770208000
    measured = integrate([(0, 2*NS, 2048, 0, 4, 80)],
                         [(NS, 3*NS, "producer")], NS//2, 3*NS//2)
    assert measured["whole"]["sample_seconds"] == 1
    assert measured["producer"]["sample_seconds"] == 0.5
    assert measured["none"]["sample_seconds"] == 0.5
    assert measured["whole"]["1to3_GiB_s_seconds"] == 1
    # Concurrent flushes only subdivide previous "none"; merge stages retain
    # priority. Produce outranks route, and route outranks the other flush work.
    mixed = [(0, 10*NS, "flush.produce"), (2*NS, 12*NS, "flush.route"),
             (NS, 13*NS, "flush.sort"), (4*NS, 6*NS, "producer"),
             (6*NS, 7*NS, "drain"), (7*NS, 8*NS, "metadata"),
             (8*NS, 9*NS, "retirement"), (9*NS, 10*NS, "trl.rela")]
    sample = [(0, 13*NS, 1024, 0, 4, 80)]
    default = integrate(sample, mixed, 0, 13*NS)
    enabled = integrate(sample, mixed, 0, 13*NS,
                        PRIORITY[:-1] + FLUSH_PRIORITY + ("none",))
    assert default["none"]["sample_seconds"] == 7
    assert enabled["flush.produce"]["sample_seconds"] == 4
    assert enabled["flush.route"]["sample_seconds"] == 2
    assert enabled["flush.sort"]["sample_seconds"] == 1
    assert "none" not in enabled
    for kind in PRIORITY[:-1] + ("whole",):
        assert default[kind] == enabled[kind]
    # Every remaining direct-duration flush phase is individually recognized.
    for kind in FLUSH_PRIORITY:
        assert list(pieces(0, 1, [(0, 1, kind)],
                           PRIORITY[:-1] + FLUSH_PRIORITY + ("none",))) == [(0, 1, kind)]


def integrate(samples, phases, start, end, priority=PRIORITY):
    totals = defaultdict(lambda: [0.0] * 8)
    for a, b, read, write, cores, busy in samples:
        a, b = max(a, start), min(b, end)
        if a >= b:
            continue
        rate = (read + write) / 1024
        for lo, hi, kind in pieces(a, b, phases, priority):
            dt = (hi-lo) / NS
            for label in ("whole", kind):
                row = totals[label]
                row[0] += dt
                row[1] += read / 1024 * dt
                row[2] += write / 1024 * dt
                row[3] += cores * dt
                row[4] += busy * dt
                row[5 + (0 if rate < 1 else 1 if rate < 3 else 2)] += dt
    result = {}
    for label, row in totals.items():
        assert abs(sum(row[5:])-row[0]) < 1e-6
        result[label] = dict(zip(
            ("sample_seconds", "read_GiB_s", "write_GiB_s", "cores", "busy_percent",
             "lt1_GiB_s_seconds", "1to3_GiB_s_seconds", "ge3_GiB_s_seconds"),
            [row[0]] + [v/row[0] for v in row[1:5]] + row[5:]))
    if "whole" in result:
        assert abs(sum(v["sample_seconds"] for k, v in result.items() if k != "whole")
                   - result["whole"]["sample_seconds"]) < 1e-6
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path, nargs="?")
    parser.add_argument("profile", type=Path, nargs="?")
    parser.add_argument("--start", type=ns)
    parser.add_argument("--end", type=ns)
    parser.add_argument("--window", action="append", default=[], metavar="NAME:START:END")
    parser.add_argument("--flush-phases", action="store_true",
                        help="subdivide none using flush phases; priority is printed in output")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("interval-clipping assertions passed")
        if args.run is None:
            return
    if args.run is None or args.profile is None:
        parser.error("run and profile directories are required")
    priority = PRIORITY[:-1] + FLUSH_PRIORITY + ("none",) if args.flush_phases else PRIORITY
    phase_names = dict(PHASES)
    if args.flush_phases:
        phase_names.update((kind, kind) for kind in FLUSH_PRIORITY)
    log = (args.run / "run.log").read_text()
    phases, runtime = read_phases(log, phase_names), None
    for line in log.splitlines():
        if line.startswith("Load runtime(sec):"):
            runtime = line.split(":", 1)[1].strip()
    with (args.run / "memory-samples.tsv").open() as stream:
        first = next(csv.DictReader(stream, delimiter="\t"))
    epoch = (int(first["unix_ms"]) - int(first["elapsed_ms"])) * 10**6
    start = args.start if args.start is not None else epoch
    if args.end is None and runtime is None:
        parser.error("unfinished load requires --end")
    end = args.end if args.end is not None else epoch + ns(runtime)
    samples = []
    with (args.profile / "io-cpu-subsecond.tsv").open() as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            if row["sample_valid"] != "1":
                continue
            b = int(row["unix_ns"])
            a = b - int(Decimal(row["interval_ms"]) * 10**6)
            samples.append((a, b, float(row["read_MiB_s"]), float(row["write_MiB_s"]),
                            float(row["cpu_cores"]), float(row["util_percent"])))
    windows = [("load", start, end)]
    for window in args.window:
        name, a, b = window.split(":")
        windows.append((name, ns(a), ns(b)))
    output = {"priority": priority, "flush_phases": args.flush_phases,
              "bound_note": "Default ledger-epoch bounds are approximate",
              "windows": {name: {"begin_ns": a, "end_ns": b, "direct_seconds": (b-a)/NS,
                                  "bins": integrate(samples, phases, a, b, priority)}
                          for name, a, b in windows}}
    print(json.dumps(output, indent=2))


if __name__ == "__main__":
    main()
