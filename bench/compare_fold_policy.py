#!/usr/bin/env python3
"""Compare completed fresh 5B A--F/M1 candidates using archived telemetry only.

Does not open a database or launch a workload. Whole-job input sizes describe
merge plans, not physical bytes executed inside a phase; the latter come from
the device counters. Reused output bucket IDs are separated by producer start.
"""
import argparse
import csv
import datetime
import json
import pathlib
import re
import subprocess
import sys

HELPER = pathlib.Path(__file__).with_name("analyze_ycsb_interval.py")
HEARTBEAT = re.compile(
    r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) ([0-9.]+) sec: (\d+) operations;")
PHASE = re.compile(
    r"begin_unix_us=(\d+) end_unix_us=(\d+).*?phase=(\S+) subject=(\S+)")
FINAL_PREFIXES = (
    "[axiom-scan] phase=foreground ", "[axiom-routing-memory] ",
    "[axiom-routing-fpr] ", "[axiom-fence-lookup] ",
    "[axiom-cache] phase=foreground ", "[axiom-memory] ")


def fields(line):
    result = {}
    for key, value in re.findall(r"([A-Za-z0-9_.-]+)=([^\s\]]+)", line):
        if re.fullmatch(r"-?\d+", value):
            value = int(value)
        elif re.fullmatch(r"-?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?", value):
            value = float(value)
        result[key] = value
    return result


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_log(path):
    stage = "load"
    starts, tags, jobs, plans, live = {}, {}, [], {}, {}
    counts = {name: {} for name in ("load", "run", "cleanup")}
    checks, missing, violations = 0, 0, []
    with path.open() as stream:
        for number, line in enumerate(stream, 1):
            if line.startswith("Run threads:"):
                stage = "run"
            elif line.startswith("Run runtime(sec):"):
                stage = "cleanup"
            hb = HEARTBEAT.match(line)
            # Clients can complete a few calls before the reporter's first
            # (zero-second) heartbeat; zero operations is not required.
            if hb and float(hb[2]) == 0:
                require(stage not in starts, f"duplicate {stage} zero heartbeat")
                starts[stage] = datetime.datetime.strptime(
                    hb[1], "%Y-%m-%d %H:%M:%S").replace(
                        tzinfo=datetime.timezone.utc).timestamp()
            for prefix in FINAL_PREFIXES:
                if line.startswith(prefix):
                    require(prefix not in tags, f"duplicate final tag: {prefix}")
                    tags[prefix] = fields(line)
            if "[tiering] alloc-out " in line:
                match = re.search(r"\[tiering\] alloc-out (bucket-\d+)", line)
                if match:
                    plans.pop(match[1], None)
            if "[tiering] cooperative-plan " in line:
                parsed = fields(line)
                if isinstance(parsed.get("input-work-bytes"), int) and "out" in parsed:
                    plans[parsed["out"]] = parsed["input-work-bytes"]
            event = PHASE.search(line)
            if event:
                begin, end = int(event[1]) / 1e6, int(event[2]) / 1e6
                name, subject = event[3], event[4]
                if name == "merge.producers.begin":
                    job = {"subject": subject, "begin": begin,
                           "whole_job_planned_input_bytes": plans.pop(subject, None)}
                    jobs.append(job)
                    live[subject] = job
                elif subject in live:
                    if name == "merge.producers.complete":
                        live[subject]["producer_end"] = end
                    elif name == "merge-retire-delete":
                        live.pop(subject)["retire_end"] = end
            for label, needle in (
                    ("optional_scan_claims", "[scan-fold-policy] source-tier="),
                    ("preterminal_claims", "[tiering] preterminal-fold-claim "),
                    ("upper_resident_claims", "[tiering] upper-resident-fold-claim "),
                    ("idle_folds", "[tiering] idle-fold ")):
                if needle in line:
                    counts[stage][label] = counts[stage].get(label, 0) + 1
                    if label in ("preterminal_claims", "upper_resident_claims") and "stable-value=1" in line:
                        key = "stable_young_generation_claims"
                        counts[stage][key] = counts[stage].get(key, 0) + 1
            for peak, limit in (("total-route-peak-bytes", "transient-limit-bytes"),
                                ("memory-peak-bytes", "memory-limit-bytes")):
                if peak + "=" not in line:
                    continue
                parsed = fields(line)
                if not all(isinstance(parsed.get(k), int) for k in (peak, limit)):
                    missing += 1
                else:
                    checks += 1
                    if parsed[peak] > parsed[limit]:
                        violations.append({"line": number, "peak": parsed[peak],
                                           "limit": parsed[limit], "kind": peak})
    require("run" in starts and "load" in starts, "missing phase zero heartbeat")
    require(len(tags) == len(FINAL_PREFIXES), "missing final engine telemetry")
    return starts, tags, jobs, counts, {
        "complete_profile_checks": checks,
        "incomplete_profile_lines": missing,
        "violations": violations,
        "caveat": "Checks cover parseable emitted profiles, not unobserved peaks."}


def interval(directory, start, seconds):
    data = json.loads(subprocess.check_output([
        sys.executable, str(HELPER), str(directory), "--start", str(start),
        "--end", str(start + seconds)], text=True))
    resources = data.get("resources", {})
    require(resources.get("sample_seconds", 0) > 0, "missing resource samples")
    resources.pop("device_weighted_queue", None)
    resources["requested_seconds"] = seconds
    resources["coverage_fraction"] = resources["sample_seconds"] / seconds
    resources["cpu_total_seconds"] = (
        resources["cpu_user_seconds"] + resources["cpu_system_seconds"])
    return resources


def whole_process_span(directory):
    """Sampler survives engine teardown, unlike its internal memory sampler."""
    first, last = None, None
    with (directory / "cpu-io-samples.tsv").open() as stream:
        metadata = stream.readline()
        require(fields(metadata).get("clk_tck") == 100,
                "interval helper requires the archived 100 Hz tick format")
        for row in csv.DictReader(stream, delimiter="\t"):
            stamp = int(row["unix_us"]) / 1e6
            if first is None:
                first = stamp
            last = stamp
    require(first is not None and last > first, "empty process sampler span")
    return first, last - first


def operation_count(workload):
    require(workload in tuple("ABCDEF") + ("M1",), "unsupported workload")
    return {"C": 500_000_000, "E": 200_000_000}.get(workload, 1_000_000_000)


def cache_contract(summary, shared=None, *, allow_elastic=False):
    """Do not silently describe borrowed cache capacity as micro-cache-only."""
    if not summary.get("cache_share_pipeline", False):
        require(summary["cache_capacity_bytes"] == 65536, "wrong cache size")
        return {"mode": "fixed", "floor_bytes": 65536, "peak_loan_bytes": 0}
    require(allow_elastic, "elastic cache requires explicit comparison opt-in")
    require(summary.get("cache_obligatory_floor_bytes") == 65536,
            "wrong obligatory cache floor")
    require(shared is not None and shared.get("validation") == "PASS",
            "missing shared-cache bound validation")
    require(shared["obligatory_floor_bytes"] == 65536 and
            shared["terminal_cache_bytes"] == 0, "cache floor/drain validation")
    loan = int(shared["foreground"]["elastic_bytes"])
    peak = shared["charged_peak_loan_bytes"]
    require(0 <= loan <= peak <= shared["pipeline_limit_bytes"] and
            summary["cache_capacity_bytes"] == 65536 + loan,
            "shared cache capacity/charge mismatch")
    return {"mode": "pipeline-sharing", "floor_bytes": 65536,
            "foreground_loan_bytes": loan, "peak_loan_bytes": peak,
            "pipeline_limit_bytes": shared["pipeline_limit_bytes"],
            "caveat": "Loans include payload and slab metadata; fixed control is separately reported. Not a 64KiB-only cache."}


def analyze(directory, *, allow_elastic=False):
    directory = directory.resolve()
    summary = json.loads((directory / "summary.json").read_text())
    require(summary["validation"] == "PASS", "run did not validate")
    require(summary["engine"] == "axiom", "requires Axiom engine telemetry")
    expected = operation_count(summary["workload"])
    require(summary["records"] == 5_000_000_000, "not a fresh 5B arm")
    require(summary["transactions"] == expected, "wrong transaction count")
    shared = (json.loads((directory / "shared-cache.json").read_text())
              if summary.get("cache_share_pipeline", False) else None)
    cache_mode = cache_contract(summary, shared, allow_elastic=allow_elastic)
    metrics = summary["metrics"]
    require(metrics["Load threads"] == 16 and metrics["Run threads"] == 96,
            "wrong client counts")
    starts, tags, jobs, counts, bounds = read_log(directory / "run.log")
    runtime = metrics["Run runtime(sec)"]
    cleanup = metrics["Run cleanup(sec)"]
    run_resources = interval(directory, starts["run"], runtime)
    load_resources = interval(directory, starts["load"], metrics["Load runtime(sec)"])
    whole_resources = interval(directory, *whole_process_span(directory))
    latencies = {kind: fields(block) for kind, block in re.findall(
        r"\[([A-Z_]+): ([^\]]+)\]", summary["final_workload_histogram"])}
    lo, hi = starts["run"], starts["run"] + runtime
    overlapping = []
    for job in jobs:
        end = job.get("retire_end", float("inf"))
        if job["begin"] < hi and end > lo:
            overlapping.append({**job, "overlap_seconds": min(end, hi) - max(job["begin"], lo)})
    route = tags["[axiom-routing-memory] "]
    route_keys = (
        "bytes_without_fences", "bytes_with_fences", "physical_routes",
        "bpe_without_fences", "fence_bpe_physical", "bpe_with_fences",
        "logical_route_allocation_bytes", "logical_fence_bytes", "fence_chunks",
        "fence_buckets", "fence_chunk_struct_bytes", "bucket_metadata_allocation_bytes",
        "duplicate_entries", "route_scratch_reserved_bytes", "route_scratch_reserved_peak_bytes")
    resources = summary["whole_process_resources"]
    return {
        "directory": str(directory), "workload": summary["workload"],
        "validation": summary["validation"], "metrics": metrics,
        "cache_contract": cache_mode,
        "workload_calls": summary["workload_calls"], "latency_microseconds": latencies,
        "mixed_logical_counts": summary.get("mixed_logical_counts"),
        "peak_process_RSS_GiB": resources["Maximum resident set size (kbytes)"] / 2**20,
        "whole_process_resources_including_load_cleanup": resources,
        "load_resources": load_resources, "workload_resources": run_resources,
        "whole_process_sampled_resources_including_load_cleanup": whole_resources,
        "workload_cpu_us_per_operation": run_resources["cpu_total_seconds"] * 1e6 / expected,
        "whole_process_cpu_seconds": resources["User time (seconds)"] + resources["System time (seconds)"],
        "throughput_including_cleanup_ops_s": expected / (runtime + cleanup),
        "load_run_cleanup_seconds": metrics["Load runtime(sec)"] + runtime + cleanup,
        "final_scan": tags["[axiom-scan] phase=foreground "],
        "routing": {key: route[key] for key in route_keys},
        "fpr": tags["[axiom-routing-fpr] "],
        "fence_lookup": tags["[axiom-fence-lookup] "],
        "cache": tags["[axiom-cache] phase=foreground "],
        "memory_bounds": tags["[axiom-memory] "],
        "emitted_transient_profile_checks": bounds, "fold_claims_by_phase": counts,
        "workload_overlapping_merge_count": len(overlapping),
        "workload_overlapping_merges_with_plan_bytes": sum(
            job["whole_job_planned_input_bytes"] is not None for job in overlapping),
        "largest_merges_overlapping_workload": sorted(
            overlapping, key=lambda job: job["whole_job_planned_input_bytes"] or 0,
            reverse=True)[:10],
        "long_merges_overlapping_workload": [
            job for job in overlapping if job["overlap_seconds"] >= 30],
    }


def compare(old, new):
    require(old["workload"] == new["workload"], "different workloads")
    ratio = lambda key: new[key] / old[key]
    return {
        "method": "Existing completed control vs fresh candidate; 5B records, 16/96 clients, 64KiB protected cache floor. Cache mode and any pipeline loans are explicit in each cache_contract. No new control or workload execution by this tool.",
        "boundary_caveat": "Resources use wholly enclosed samples between second-resolution zero heartbeats and reported phase runtimes. No extrapolation; CPU includes background and telemetry threads.",
        "io_caveat": "Device-wide bytes/counts on the exclusively locked benchmark device; millisecond-derived queue and latency metrics excluded.",
        "merge_caveat": "Whole-job planned input sizes are not exact phase I/O. Log interleaving can omit a plan; coverage is reported. Large jobs can cross phase boundaries.",
        "baseline": old, "candidate": new,
        "throughput_ratio": new["metrics"]["Run throughput(ops/sec)"] / old["metrics"]["Run throughput(ops/sec)"],
        "throughput_ratio_including_cleanup": ratio("throughput_including_cleanup_ops_s"),
        "workload_cpu_per_operation_ratio": ratio("workload_cpu_us_per_operation"),
        "whole_process_cpu_ratio": ratio("whole_process_cpu_seconds"),
        "load_run_cleanup_time_ratio": ratio("load_run_cleanup_seconds"),
        "peak_RSS_ratio": ratio("peak_process_RSS_GiB"),
        "workload_read_bytes_ratio": new["workload_resources"]["read_GiB"] / old["workload_resources"]["read_GiB"],
        "workload_write_bytes_ratio": new["workload_resources"]["write_GiB"] / old["workload_resources"]["write_GiB"],
        "whole_process_read_bytes_ratio": new["whole_process_sampled_resources_including_load_cleanup"]["read_GiB"] / old["whole_process_sampled_resources_including_load_cleanup"]["read_GiB"],
        "whole_process_write_bytes_ratio": new["whole_process_sampled_resources_including_load_cleanup"]["write_GiB"] / old["whole_process_sampled_resources_including_load_cleanup"]["write_GiB"],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=pathlib.Path)
    parser.add_argument("candidate", type=pathlib.Path)
    parser.add_argument("--allow-elastic-cache", action="store_true",
                        help="Explicitly compare a validated pipeline-sharing cache candidate")
    parser.add_argument("--output", type=pathlib.Path, help="Optional new report; refuses to overwrite")
    args = parser.parse_args()
    result = compare(analyze(args.baseline, allow_elastic=args.allow_elastic_cache),
                     analyze(args.candidate, allow_elastic=args.allow_elastic_cache))
    encoded = json.dumps(result, indent=2, allow_nan=False) + "\n"
    if args.output:
        with args.output.open("x") as stream:
            stream.write(encoded)
    else:
        print(encoded, end="")


if __name__ == "__main__":
    main()
