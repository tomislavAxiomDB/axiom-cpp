#!/usr/bin/env python3
"""Derive relational API costs from completed, immutable benchmark archives.

No database is opened and no engine configuration is changed. The sole optional
write is a new JSON result. These historical comparisons attribute total costs,
not individual causal CPU symbols or representative gains from a proposed fix.
"""

import argparse
import hashlib
import json
from pathlib import Path


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


class Inputs:
    def __init__(self):
        self.files = {}

    def read(self, path):
        path = path.resolve()
        self.files[str(path)] = digest(path)
        return json.loads(path.read_text())

    def events(self, path):
        path = path.resolve()
        self.files[str(path)] = digest(path)
        with path.open() as source:
            for line in source:
                if line.strip():
                    yield json.loads(line)


def resource_cost(inputs, path, measurement, legacy, ticks_per_second):
    begin, end = (measurement[k] for k in ("begin_monotonic_ns", "end_monotonic_ns"))
    rows = [row for row in inputs.events(path) if begin <= row["monotonic_ns"] <= end]
    if len(rows) < 2:
        raise ValueError(f"Insufficient measurement samples: {path}")
    first, last = rows[0], rows[-1]
    duration = (last["monotonic_ns"] - first["monotonic_ns"]) / 1e9
    if duration <= 0:
        raise ValueError(f"Invalid sampling interval: {path}")
    process = (lambda row: row) if legacy else (lambda row: row["process"])
    identities = {(process(row)["pid"], process(row)["start_ticks"]) for row in rows}
    if len(identities) != 1:
        raise ValueError(f"Process identity changed: {path}")
    cpu_seconds = (process(last)["cpu_ticks"] - process(first)["cpu_ticks"]) / ticks_per_second
    device_field = "device_stat" if legacy else "nvme2n1"
    a, b = first[device_field], last[device_field]
    counters = {
        "read_ios": b[0] - a[0],
        "read_bytes": (b[2] - a[2]) * 512,
        "write_ios": b[4] - a[4],
        "write_bytes": (b[6] - a[6]) * 512,
    }
    if cpu_seconds < 0 or any(value < 0 for value in counters.values()):
        raise ValueError(f"Counter moved backwards: {path}")
    estimated_commits = duration * measurement["committed_s"]
    return {
        "source": str(path),
        "sample_count": len(rows),
        "process_identity": dict(zip(("pid", "start_ticks"), identities.pop())),
        "first_sample_monotonic_ns": first["monotonic_ns"],
        "last_sample_monotonic_ns": last["monotonic_ns"],
        "covered_seconds": duration,
        "first_sample_offset_seconds": (first["monotonic_ns"] - begin) / 1e9,
        "last_sample_gap_seconds": (end - last["monotonic_ns"]) / 1e9,
        "maximum_sample_gap_seconds": max((b["monotonic_ns"] - a["monotonic_ns"]) / 1e9
                                          for a, b in zip(rows, rows[1:])),
        "normalization": "counter_delta / covered_seconds / full_phase_committed_s",
        "normalizing_commits_at_full_phase_rate": estimated_commits,
        "ticks_per_second": ticks_per_second,
        "process_cpu_seconds": cpu_seconds,
        "process_average_cores": cpu_seconds / duration,
        "process_cpu_us_per_committed": cpu_seconds / estimated_commits * 1e6,
        "host_device": "/dev/nvme2n1",
        "host_device_counters": counters,
        "host_device_per_committed": {key: value / estimated_commits for key, value in counters.items()},
    }


def read_arm(inputs, packet, legacy, ticks_per_second):
    summary = inputs.read(packet / "summary.json")
    if summary["state"] != "PASS":
        raise ValueError(f"Incomplete packet: {packet}")
    events = list(inputs.events(packet / ("diagnostic.jsonl" if legacy else "run.jsonl")))
    load = next(row for row in events if row.get("event") == "phase" and row.get("phase") == "load")
    load = dict(load, entries_s=load["records"] / load["seconds"])
    phases = [row for row in events if row.get("event") == "phase" and
              row.get("phase") in ("mixed-warmup", "mixed-measurement")]
    if len(phases) != 2:
        raise ValueError(f"Expected warmup and measurement: {packet}")
    resource = next(row for row in events if row.get("event") == "resources" and row.get("phase") == "mixed")
    commits = sum(row["committed"] for row in phases)
    counter_names = ("gets", "probes", "false_probes", "get_device_ops", "get_device_ns", "page_reads",
                     "scan_calls", "scan_device_ops", "scan_device_ns", "scan_memtable_index_builds",
                     "scan_memtable_tail_records", "scan_pages_read", "scan_pages_decoded",
                     "scan_runs_consulted", "scan_waves")
    deltas = {key: resource["after"][key] - resource["before"][key] for key in counter_names}
    return {
        "packet": str(packet),
        "load": load,
        "measurement": summary["measurement"],
        "completion": summary["complete"],
        "sampled_measurement_cost": resource_cost(inputs, packet / ("resources.jsonl" if legacy else "run-resources.jsonl"),
                                                  summary["measurement"], legacy, ticks_per_second),
        "engine_counters": {
            "interval": "warmup plus measurement; excludes loading",
            "committed": commits,
            "deltas": deltas,
            "per_committed": {key: value / commits for key, value in deltas.items()},
            "before": resource["before"],
            "after": resource["after"],
        },
    }


def source_comparison(inputs, old_root, new_root):
    old = inputs.read(old_root / "tx/source-manifest.json")
    new = inputs.read(new_root / "seal.json")
    prefix = str(new_root / "source") + "/"
    new_files = {key[len(prefix):]: value for key, value in new["files"].items() if key.startswith(prefix)}
    categories = {}
    for prefix in ("include/", "src/", "lib/", "bench/workloads/"):
        common = sorted(key for key in old["files"].keys() & new_files.keys() if key.startswith(prefix))
        changed = [key for key in common if old["files"][key] != new_files[key]]
        mismatches = []
        for key in common:
            for root, expected in ((Path(old["snapshot"]), old["files"][key]),
                                   (new_root / "source", new_files[key])):
                if digest(root / key) != expected:
                    mismatches.append(str(root / key))
        categories[prefix] = {"common_count": len(common), "changed": changed,
                              "archive_content_hash_mismatches": mismatches}
    return {
        "old_source": old["snapshot"], "new_source": str(new_root / "source"),
        "new_base_commit": new["base_commit"], "categories": categories,
        "all_common_core_and_workload_sources_identical": all(
            not category["changed"] and not category["archive_content_hash_mismatches"]
            for category in categories.values()),
        "added_source_paths": sorted(new_files.keys() - old["files"].keys()),
    }


def artifact(path, expected):
    actual = digest(path)
    return {"path": str(path), "sha256": actual, "expected_sha256": expected, "matches": actual == expected}


def analytical_model(shape, weights, source_root):
    """Transcribed codec/path formulas, not observed I/O or timings."""
    w, d, customers, items, orders, lines = (shape[key] for key in
        ("warehouses", "districts", "customers", "items", "initial_orders", "lines"))
    payload = shape["value_bytes"]
    # table -> (initial rows, primary uint64 columns, non-primary uint64 columns)
    tables = {"warehouse": (w, 1, 1), "district": (w*d, 2, 2),
              "customer": (w*d*customers, 3, 3), "item": (items, 1, 1),
              "stock": (w*items, 2, 3), "order": (w*d*orders, 3, 3),
              "order_line": (w*d*orders*lines, 4, 5), "new_order": (w*d*orders, 3, 0)}
    rows = {}
    for name, (count, primary, values) in tables.items():
        queue = name == "new_order"
        numeric = primary + values
        columns = numeric + (not queue)
        old_key = 5 + 9*primary + 1
        old_value = 0 if queue else payload
        new_key = 14 + 9*primary + 1
        new_value = 1 + (columns+7)//8 + numeric*8
        if not queue:
            new_value += 4 + payload - 1 - values*8
        rows[name] = {"entries": count, "old_key_bytes": old_key, "old_value_bytes": old_value,
                      "new_key_bytes": new_key, "new_value_bytes": new_value}
    # Three indexed uint64s plus one missing primary uint64 suffix. Each tuple
    # has its own terminator. Native empty include-row still stores its version.
    rows["orders_by_customer"] = {"entries": w*d*orders, "old_key_bytes": 9+28+10,
                                  "old_value_bytes": 0, "new_key_bytes": 22+28+10, "new_value_bytes": 1}
    for row in rows.values():
        row["old_user_bytes_per_entry"] = row["old_key_bytes"] + row["old_value_bytes"]
        row["new_user_bytes_per_entry"] = row["new_key_bytes"] + row["new_value_bytes"]
    old_bytes = sum(row["entries"]*row["old_user_bytes_per_entry"] for row in rows.values())
    new_bytes = sum(row["entries"]*row["new_user_bytes_per_entry"] for row in rows.values())
    distinct_stock = min(items, lines*shape["stock_window"])
    probes = {"new-order": (2+2*lines, 5+4*lines, 4, 7+2*lines),
              "payment": (3, 7, 1, 5), "order-status": (2+lines, 2+lines, 3, 3),
              "delivery": (3+lines, 6+2*lines, 3+lines, 6+2*lines),
              "stock-level": (1+distinct_stock, 1+distinct_stock, 2, 2)}
    names = ("old_read_key_requests", "new_read_key_requests", "old_read_api_calls", "new_read_api_calls")
    operations = {op: dict(zip(names, counts)) for op, counts in probes.items()}
    weighted = {name: sum(operations[op][name]*weight for op, weight in weights.items()) / sum(weights.values())
                for name in names}
    return {
        "kind": "Analytical formulas independently checked against sealed codec and business-operation source",
        "sources": [str(source_root / file) for file in
                    ("src/encoding.cpp", "src/relational_codec.cpp", "src/relational.cpp",
                     "bench/workloads/relational_model.h", "bench/workloads/relational_operations.h",
                     "bench/relational/order_model.h", "bench/relational/order_engines.h")],
        "initial_user_key_value_bytes": {"tables": rows, "old": old_bytes, "new": new_bytes,
            "change_percent": (new_bytes/old_bytes-1)*100,
            "scope": "User key plus value only; excludes CF prefix, internal sequence/type, WAL/page framing, catalog, fences and physical duplication."},
        "full_body_operation_reads": {"per_type": operations, "weighted": weighted,
            "scope": "Successful nonempty full-body attempts before commit validation; excludes scans and catalog commit checks. A MultiGet counts once as an API call and once per key as requests.",
            "stock_level_assumption": "Full stock window; generated consecutive item IDs yield min(items, lines*stock_window) distinct stock keys.",
            "warning": "Read requests are not extra disk I/O. Memtables, routing negatives, batched reads, conflicts and internal validation change actual work."},
    }


def analyze(args):
    inputs = Inputs()
    old_root, new_root, repeat_root = (path.resolve() for path in (args.legacy_root, args.relational_root, args.repeat_root))
    arms = {
        "hand_managed": read_arm(inputs, old_root / "tx", True, args.ticks_per_second),
        "relational": read_arm(inputs, new_root / "representative-axiom-r1", False, args.ticks_per_second),
        "relational_repeat": read_arm(inputs, repeat_root / "representative-axiom", False, args.ticks_per_second),
    }
    old_plan = inputs.read(old_root / "tx/plan.json")
    new_plan = inputs.read(new_root / "representative-axiom-r1/plan-executable.json")
    old_profile = inputs.read(old_root / "tx/snapshot_production_profile.json")
    new_profile = inputs.read(new_root / "profiles/snapshot_production_profile.json")
    old_mix = inputs.read(old_root / "tx/relational_mixed_profile.json")
    new_mix = inputs.read(new_root / "profiles/relational_mixed_profile.json")
    repeat_plan = inputs.read(repeat_root / "representative-axiom/plan.json")
    repeat_profile = inputs.read(Path(repeat_plan["engine_profile"]))
    repeat_mix = inputs.read(Path(repeat_plan["mixed_profile"]))
    repeat_seal = inputs.read(Path(repeat_plan["seal"]))
    old, new = arms["hand_managed"], arms["relational"]
    weighted = {}
    weight_sum = sum(new_mix["weights"].values())
    for name, weight in new_mix["weights"].items():
        a = old["measurement"]["by_type"][name]["latency_committed"]["mean_us"]
        b = new["measurement"]["by_type"][name]["latency_committed"]["mean_us"]
        weighted[name] = {"old_mean_us": a, "new_mean_us": b, "mean_change_percent": (b / a - 1) * 100,
                          "configured_weight": weight / weight_sum, "weighted_extra_us": (b - a) * weight / weight_sum}
    extra = sum(row["weighted_extra_us"] for row in weighted.values())
    for row in weighted.values():
        row["share_of_weighted_extra_latency"] = row["weighted_extra_us"] / extra
    source = source_comparison(inputs, old_root, new_root)
    seal = inputs.read(new_root / "launch-correction-1/seal-complete.json")
    binaries = {"hand_managed": artifact(Path(old_plan["argv"][0]), old_plan["binary_sha256"]),
                "relational": artifact(Path(new_plan["binary"]), seal["files"][new_plan["binary"]]),
                "relational_repeat": artifact(Path(repeat_plan["binary"]), repeat_seal["files"][repeat_plan["binary"]])}
    rate_change = (new["measurement"]["committed_s"] / old["measurement"]["committed_s"] - 1) * 100
    a, b = old["sampled_measurement_cost"], new["sampled_measurement_cost"]
    percent = lambda before, after: (after / before - 1) * 100
    result = {
        "state": "ANALYSIS_COMPLETE", "scope": "Archive-only attribution; no benchmark or database opened",
        "arms": arms,
        "comparison": {
            "committed_throughput_change_percent": rate_change,
            "load_duration_ratio": new["load"]["seconds"] / old["load"]["seconds"],
            "process_cpu_per_commit_change_percent": percent(a["process_cpu_us_per_committed"], b["process_cpu_us_per_committed"]),
            "host_device_per_commit_change_percent": {key: percent(a["host_device_per_committed"][key], value)
                                                       for key, value in b["host_device_per_committed"].items()},
            "weighted_extra_mean_latency_us": extra, "per_type_latency": weighted,
        },
        "configuration": {
            "production_profiles_identical": old_profile == new_profile,
            "mixed_profiles_identical": old_mix == new_mix,
            "launch_environments_identical": old_plan["environment"] == new_plan["environment"],
            "repeat_engine_profile_identical": new_profile["engines"]["axiom"] == repeat_profile["engines"]["axiom"],
            "repeat_mixed_profile_identical": new_mix == repeat_mix,
            "repeat_launch_environment_identical": new_plan["environment"] == repeat_plan["environment"],
            "repeat_shape_identical": new_plan["shape"] == repeat_plan["shape"],
            "axiom_engine": new_profile["engines"]["axiom"], "mixed": new_mix,
            "shape": new_plan["shape"], "loaders": new_plan["loaders"],
            "initial_entries": new["load"]["records"],
            "legacy_command": old_plan["argv"], "relational_plan": str(new_root / "representative-axiom-r1/plan-executable.json"),
            "performance_build_check": inputs.read(new_root / "configuration-rejection.json"),
            "durability": "Both already use WAL-enabled synchronous mixed transactions; WAL-enabled nonsync loading plus Flush.",
        },
        "source_comparison": source, "binaries": binaries,
        "analytical_model": analytical_model(new_plan["shape"], new_mix["weights"], new_root / "source"),
        "diagnostic_fixture": {
            "source": str(new_root / "source/bench/relational/order_comparison.cpp"),
            "adapters": str(new_root / "source/bench/relational/order_engines.h"),
            "plans": str(new_root / "qualification/orders-performance-fixture-1"),
            "restriction": "Legacy is rejected in production mode. Fixture permits <=100003 initial entries, zero warmup/measurement seconds.",
            "use": "Same-binary deterministic legacy/native business paths can establish call/byte counts; fixture timings are not representative performance.",
        },
        "limitations": [
            "Independent historical runs are not randomized isolated API ablations; physical formats, tree histories and completed operation populations differ.",
            "New typed rows duplicate primary columns and add codec metadata; the nominal 128-byte setting does not make physical bytes identical.",
            "Old loading inserts encoded KV directly. New loading performs constrained relational Insert in byte-bounded transactions.",
            "The measured reusable library predates foreign-key support. Foreign-key checks do not explain these historical costs.",
            "CPU is /proc/PID/stat user+system ticks across all native engine threads, including maintenance and failed attempts; default Linux USER_HZ is 100.",
            "First/last samples strictly inside measurement cover approximately 1799 of 1800 seconds. Per-commit normalization uses the whole phase rate, not an exact committed count at sampled boundaries.",
            "Raw device counters are host-wide and include foreground/background work. Host writes are neither NAND writes nor isolated logical write amplification.",
            "Engine counters cover warmup plus measurement, unlike the sampled CPU/device interval. The gets counter must not be interpreted as all keys read by MultiGet or scans.",
            "Weighted latency shares are arithmetic prioritization evidence, not causal attribution of elapsed or CPU cost.",
            "Old/new RSS values describe different completed populations. Old full process-group memory is unavailable; do not compare it to new cgroup peaks.",
            "Two closely agreeing native runs support repeatability of the observed native result, not statistical proof or an isolated optimization gain.",
        ],
    }
    if not source["all_common_core_and_workload_sources_identical"] or not all(row["matches"] for row in binaries.values()):
        raise ValueError("Source or binary provenance mismatch")
    for field in ("production_profiles_identical", "mixed_profiles_identical", "launch_environments_identical",
                  "repeat_engine_profile_identical", "repeat_mixed_profile_identical",
                  "repeat_launch_environment_identical", "repeat_shape_identical"):
        if not result["configuration"][field]:
            raise ValueError(f"Configuration comparison failed: {field}")
    result["input_sha256"] = inputs.files
    result["analysis_script_sha256"] = digest(Path(__file__))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--legacy-root", type=Path, default=Path("/mnt/ebs-archive/axiom-page-checksums.20261027"))
    parser.add_argument("--relational-root", type=Path, default=Path("/mnt/ebs-archive/axiom-relational-layer.20261027"))
    parser.add_argument("--repeat-root", type=Path, default=Path("/mnt/ebs-archive/axiom-myrocks-relational.20261028"))
    parser.add_argument("--ticks-per-second", type=int, default=100)
    parser.add_argument("--output", type=Path, help="Create a new JSON file; refuses overwrite")
    args = parser.parse_args()
    if args.ticks_per_second <= 0:
        parser.error("--ticks-per-second must be positive")
    result = analyze(args)
    encoded = json.dumps(result, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with args.output.open("x") as target:
            target.write(encoded)
        print(json.dumps({"state": result["state"], "output": str(args.output), "comparison": result["comparison"]}, indent=2))
    else:
        print(encoded, end="")


if __name__ == "__main__":
    main()
