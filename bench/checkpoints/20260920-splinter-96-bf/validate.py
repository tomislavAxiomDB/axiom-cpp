#!/usr/bin/env python3
"""Read-only Splinter A--F gates; distinguish its unified pool from a microcache."""
import argparse
import collections
import json
import math
import pathlib
import re
import sys

try:
    from validate_ycsb_5b import MIX, check_telemetry, fields, require
except ModuleNotFoundError:
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))
    from validate_ycsb_5b import MIX, check_telemetry, fields, require

ORDER = "ABCDEF"
OPERATIONS = {w: (500_000_000 if w == "C" else 200_000_000 if w == "E"
                  else 1_000_000_000) for w in ORDER}
RECORDS = 5_000_000_000
CACHE_MIB = 6144
ARENA_GIB = 1128


def profile(letter):
    require(letter in ORDER, "unknown workload")
    return (96, 4 if letter == "C" else 16)


def check_log(lines, letter, records=RECORDS, operations=None,
              database="/dev/nvme2n1", *, wal_enabled=True,
              cache_mib=CACHE_MIB, memtable_mib=192, checkpoint_mib=4352):
    require(type(wal_enabled) is bool, "WAL policy must be explicit boolean")
    for name, value in (("cache", cache_mib), ("memtable", memtable_mib),
                        ("checkpoint", checkpoint_mib)):
        require(type(value) is int and value > 0, "invalid expected " + name + " MiB")
    operations = OPERATIONS[letter] if operations is None else operations
    clients, normal = profile(letter)
    scalars = collections.defaultdict(list)
    phases = []
    transitions = []
    final = {}
    running = False
    order = []
    fatal = (r"FATAL:|terminate called|Assertion .*failed|Segmentation fault|"
             r"AddressSanitizer|runtime error:|Failed to close SplinterDB|"
             r"Database (?:configuration|phase transition) failed|"
             r"Out of Space|No space left on device")
    for raw in lines:
        line = raw.rstrip("\n")
        require(not re.search(fatal, line), "fatal diagnostic")
        if line.startswith("Run threads:"):
            running = True
            order.append("run")
        m = re.fullmatch(r"((?:Load|Run) (?:threads|runtime\(sec\)|operations\(ops\)|"
                         r"throughput\(ops/sec\)|cleanup\(sec\))|"
                         r"Load-to-run transition\(sec\)|SplinterDB (?:close|open)\(sec\)): (\S+)", line)
        if m:
            scalars[m[1]].append(m[2])
            if m[1] == "Load throughput(ops/sec)":
                order.append("loaded")
            elif m[1] == "Load-to-run transition(sec)":
                order.append("transition")
        if line.startswith("SplinterDB phase:"):
            phases.append(fields(line))
        if line.startswith("SplinterDB transition:"):
            transitions.append(fields(line))
        blocks = re.findall(r"\[([A-Z_-]+): Count=([0-9]+)([^\]]*)\]", line)
        for op, n, _ in blocks:
            require(not op.endswith(("_FAILED", "-FAILED")) or int(n) == 0,
                    "failed operation " + op)
        beat = re.search(r"([0-9]+) operations;", line)
        if beat:
            counts = {op: int(n) for op, n, _ in blocks}
            require(len(counts) == len(blocks), "duplicate histogram")
            require(sum(counts.values()) == int(beat[1]), "heartbeat count mismatch")
            final["run" if running else "load"] = (int(beat[1]), counts, line)

    def number(name, positive=False):
        require(len(scalars[name]) == 1, "missing/duplicate " + name)
        value = float(scalars[name][0])
        require(math.isfinite(value) and (value > 0 if positive else value >= 0),
                "invalid " + name)
        return value

    metrics = {}
    for phase, count, threads in (("Load", records, 20), ("Run", operations, clients)):
        for key in ("threads", "operations(ops)", "runtime(sec)", "throughput(ops/sec)"):
            name = phase + " " + key
            metrics[name] = number(name, positive=True)
        require(metrics[phase + " threads"] == threads, "client count " + phase)
        require(metrics[phase + " operations(ops)"] == count, "operation count " + phase)
        require(abs(metrics[phase + " runtime(sec)"] *
                    metrics[phase + " throughput(ops/sec)"] / count - 1) < .0001,
                "throughput arithmetic " + phase)
    for name in ("Run cleanup(sec)", "Load-to-run transition(sec)",
                 "SplinterDB close(sec)", "SplinterDB open(sec)"):
        metrics[name] = number(name)
    require(not scalars["Load cleanup(sec)"], "unexpected load-only cleanup")
    require(order == ["loaded", "transition", "run"], "phase ordering")
    require(transitions == [{"reopen": "true"}], "stock reopen transition missing")
    require(metrics["Load-to-run transition(sec)"] + .0001 >=
            metrics["SplinterDB close(sec)"] + metrics["SplinterDB open(sec)"],
            "transition excludes close/open")
    metrics["End-to-end phases(sec)"] = sum(metrics[k] for k in (
        "Load runtime(sec)", "Load-to-run transition(sec)",
        "Run runtime(sec)", "Run cleanup(sec)"))
    require(set(final) == {"load", "run"}, "missing final heartbeat")
    require(final["load"][0] == records and final["load"][1].get("INSERT") == records
            and all(n == 0 for k, n in final["load"][1].items() if k != "INSERT"),
            "load insert counts")
    total, counts, heartbeat = final["run"]
    require({k for k, n in counts.items() if n} == set(MIX[letter]), "operation types")
    require(total == operations + (counts.get("UPDATE", 0) if letter == "F" else 0),
            "transaction versus engine-call count")
    for op, fraction in MIX[letter].items():
        count = counts.get(op, 0)
        require(count == operations if fraction == 1 else
                abs(count - fraction * operations) <= .01 * operations,
                "operation mix " + op)
    require(len(phases) == 2, "missing/duplicate engine profiles")
    fixed = {"thread_capacity": "128", "cache_bytes": str(cache_mib * 2**20),
             "memtable_bytes": str(memtable_mib * 2**20), "checkpoint_bytes": str(checkpoint_mib * 2**20),
             "disk_bytes": str(ARENA_GIB * 2**30), "page_bytes": "4096",
             "extent_bytes": "131072", "io_flags": "16450", "io_qd": "256",
             "fanout": "8", "filter_hash_bits": "26", "use_log": str(int(wal_enabled)),
             "queue_scale": "100", "prefetch_bytes": "0", "disable_scan_prefetch": "1",
             "memtable_bg": "2", "path": database}
    for actual, phase, n, bg in zip(phases, ("load", "run"), (20, clients), (32, normal)):
        expected = dict(fixed, phase=phase, clients=str(n), normal_bg=str(bg))
        require(actual == expected, "engine profile mismatch " + phase)
    return {"validation": "PASS", "engine": "splinter", "workload": letter,
            "records": records, "transactions": operations, "metrics": metrics,
            "cache_kind": "unified_data_metadata_and_working_pages", "wal_enabled": wal_enabled,
            "cache_capacity_bytes": cache_mib * 2**20, "data_microcache_bytes": None,
            "memtable_capacity_bytes": memtable_mib * 2**20,
            "checkpoint_distance_bytes": checkpoint_mib * 2**20,
            "arena_bytes": ARENA_GIB * 2**30, "engine_profiles": phases,
            "workload_calls": counts, "final_workload_histogram": heartbeat}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("letter", choices=tuple(ORDER))
    parser.add_argument("log", type=pathlib.Path)
    parser.add_argument("--telemetry", action="store_true")
    parser.add_argument("--wal-disabled", action="store_true")
    parser.add_argument("--expected-cache-mib", type=int, default=CACHE_MIB)
    parser.add_argument("--expected-memtable-mib", type=int, default=192)
    parser.add_argument("--expected-checkpoint-mib", type=int, default=4352)
    parser.add_argument("--qualification-records", type=int)
    parser.add_argument("--qualification-operations", type=int)
    parser.add_argument("--qualification-database")
    args = parser.parse_args()
    try:
        qualification = (args.qualification_records, args.qualification_operations,
                         args.qualification_database)
        require(not any(v is not None for v in qualification) or
                all(v is not None for v in qualification), "incomplete qualification override")
        if qualification[0] is not None:
            require(not args.telemetry, "qualification cannot masquerade as full telemetry run")
        with args.log.open() as stream:
            report = check_log(stream, args.letter,
                               args.qualification_records or RECORDS,
                               args.qualification_operations,
                               args.qualification_database or "/dev/nvme2n1",
                               wal_enabled=not args.wal_disabled,
                               cache_mib=args.expected_cache_mib,
                               memtable_mib=args.expected_memtable_mib,
                               checkpoint_mib=args.expected_checkpoint_mib)
        if args.telemetry:
            report["whole_process_resources"] = check_telemetry(args.log.parent)
        report["qualification_only"] = qualification[0] is not None
        print(json.dumps(report, indent=2))
    except (ValueError, KeyError, OSError, StopIteration) as exc:
        print("FAIL: " + str(exc), file=sys.stderr)
        sys.exit(1)
