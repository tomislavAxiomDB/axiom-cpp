#!/usr/bin/env python3
"""Run the standalone exact-positive membership study under an external flock.

Example (launch the wrapper in a tracked systemd user service):
  flock -n /mnt/nvme1/.axiom-benchmark.lock python3 <this-file> \
    --binary /absolute/path/research_positive_membership \
    --output-root /absolute/path/new-packet --mode full

These are explicit research-fixture sizes, not Axiom engine resource settings.
The runner never builds or launches the native Axiom engine.
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import time


SEEDS = (42001, 42002, 42003)
LOCK_PATH = "/mnt/nvme1/.axiom-benchmark.lock"
SOURCE_NAMES = (
    "bench/relational/research_positive_membership.cpp",
    "bench/relational/research_positive_membership.h",
    "bench/relational/research_positive_membership_tests.h",
    "bench/relational/run_positive_membership_research.py",
)


def utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def write_json(path: Path, value: object, *, immutable: bool = False) -> None:
    content = json.dumps(value, indent=2, sort_keys=True, allow_nan=False) + "\n"
    if immutable:
        with path.open("x") as destination:
            destination.write(content)
        return
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(content)
    temporary.replace(path)


def read_text(path: str | Path) -> str | None:
    try:
        return Path(path).read_text()
    except (OSError, UnicodeError):
        return None


def process_identity(pid: int) -> dict:
    stat = read_text(f"/proc/{pid}/stat")
    identity = {"pid": pid}
    if stat:
        # comm can contain whitespace and parentheses; fields follow its last ')'.
        fields = stat[stat.rfind(")") + 2 :].split()
        identity["start_ticks"] = int(fields[19])
    children = read_text(f"/proc/{pid}/task/{pid}/children")
    if children:
        identity["children"] = [process_identity(int(child)) for child in children.split()]
    return identity


def checked_capture(argv: list[str], cwd: Path | None = None) -> str:
    completed = subprocess.run(argv, cwd=cwd, capture_output=True, text=True, check=True)
    return completed.stdout.strip()


def host_metadata(repository: Path) -> dict:
    return {
        "captured_utc": utc(),
        "uname": list(platform.uname()),
        "cpu_count": os.cpu_count(),
        "cpu_affinity": sorted(os.sched_getaffinity(0)),
        "lscpu": json.loads(checked_capture(["lscpu", "--json"])),
        "meminfo": read_text("/proc/meminfo"),
        "loadavg": read_text("/proc/loadavg"),
        "cgroup": read_text("/proc/self/cgroup"),
        "git_head": checked_capture(["git", "rev-parse", "HEAD"], cwd=repository),
        "git_status": checked_capture(["git", "status", "--short"], cwd=repository),
        "environment": {
            name: os.environ[name]
            for name in ("MALLOC_ARENA_MAX", "LD_PRELOAD", "OMP_NUM_THREADS")
            if name in os.environ
        },
    }


def config(domain: int, density: float, fraction: float, seed: int,
           method: str = "certificate", key_kind: str = "integer",
           pattern: str = "balanced") -> dict:
    merge_every = max(1, round(domain * fraction))
    return {
        "domain": domain,
        "density": density,
        "mutations": 2_000_000,
        "queries": 2_000_000,
        "merge_every": merge_every,
        "seed": seed,
        "key_kind": key_kind,
        "method": method,
        "lookups_per_update": 9,
        "pattern": pattern,
    }


def matrix(mode: str) -> list[dict]:
    cases = []
    if mode == "smoke":
        for method in ("certificate", "bitmap"):
            for key_kind in ("integer", "string"):
                case = config(100_003, .99, .01, SEEDS[0], method, key_kind)
                case.update(mutations=4_000, queries=20_000)
                cases.append(case)
        return cases
    # Rotate implementation order across seeds, keeping all seed/config pairs.
    for index, seed in enumerate(SEEDS):
        seed_cases = []
        for density in (.99, .9, .5):
            for fraction in (.001, .01, .1):
                seed_cases.append(config(10_000_000, density, fraction, seed))
            seed_cases.append(config(10_000_000, density, .01, seed, "bitmap"))
        for method in ("certificate", "bitmap"):
            seed_cases.append(config(10_000_000, .99, .01, seed, method, "string"))
            seed_cases.append(config(100_000_000, .99, .01, seed, method))
        seed_cases.append(config(10_000_000, .99, .01, seed, "bitmap_overlay"))
        seed_cases.append(config(1_000_000, .999, .001, seed))
        if index % 2:
            seed_cases.reverse()
        cases.extend(seed_cases)
    for pattern in ("add", "delete"):
        for method in ("certificate", "bitmap"):
            case = config(1_000_000, .9, .001, SEEDS[0], method, pattern=pattern)
            case["mutations"] = 100_000
            cases.append(case)
    return cases


def harness_argv(binary: Path, case: dict, output: Path) -> list[str]:
    argv = [str(binary)]
    for name, value in case.items():
        argv.extend(("--" + name.replace("_", "-"), str(value)))
    argv.extend(("--output", str(output)))
    return argv


def case_name(index: int, case: dict) -> str:
    return (
        f"{index:03d}-{case['method']}-{case['key_kind']}-n{case['domain']}"
        f"-d{case['density']}-m{case['merge_every']}-s{case['seed']}-{case['pattern']}"
    )


def scalars(value: object, prefix: str = "") -> dict[str, float | int]:
    """Flatten scalar metrics only; do not pool histograms or quantile arrays."""
    if isinstance(value, bool):
        return {}
    if isinstance(value, (int, float)) and math.isfinite(value):
        return {prefix: value}
    if not isinstance(value, dict):
        return {}
    result = {}
    for key, item in value.items():
        path = f"{prefix}.{key}" if prefix else key
        result.update(scalars(item, path))
    return result


def statistics_for(values: list[float | int]) -> dict:
    return {
        "count": len(values),
        "median": statistics.median(values),
        "min": min(values),
        "max": max(values),
        "values": values,
    }


def summarize(records: list[dict]) -> dict:
    groups = defaultdict(list)
    for record in records:
        grouping = {key: value for key, value in record["config"].items() if key != "seed"}
        groups[json.dumps(grouping, sort_keys=True)].append(record)
    grouped = []
    for key, members in groups.items():
        metrics = defaultdict(list)
        for member in members:
            for name, value in scalars(member["result"]).items():
                metrics["harness." + name].append(value)
            for name, value in scalars(member["resource_usage"]).items():
                metrics["process." + name].append(value)
            metrics["runner.elapsed_seconds"].append(member["elapsed_seconds"])
        grouped.append({
            "config": json.loads(key),
            "run_ids": [member["run_id"] for member in members],
            "seeds": [member["config"]["seed"] for member in members],
            "metrics": {name: statistics_for(values) for name, values in sorted(metrics.items())},
        })
    paired = []
    for record in records:
        if record["config"]["method"] == "bitmap":
            continue
        matching_keys = set(record["config"]) - {"method", "merge_every"}
        peers = [candidate["run_id"] for candidate in records
                 if candidate["config"]["method"] == "bitmap"
                 and all(candidate["config"][key] == record["config"][key] for key in matching_keys)]
        paired.append({"candidate_run_id": record["run_id"],
                       "candidate_method": record["config"]["method"],
                       "matching_bitmap_run_ids": peers})
    return {
        "schema": "positive-membership-research-summary-v1",
        "status": "PASS",
        "completed_cases": len(records),
        "generated_utc": utc(),
        "groups": grouped,
        "paired_controls": paired,
        "limitations": [
            "Standalone single-thread CPU microbenchmark, not native Axiom/FK throughput or disk-I/O evidence.",
            "The allocator, engine memory, workers, cache, compaction and storage configuration are untouched.",
            "Three-seed medians and ranges are descriptive; they are not significance tests.",
            "Per-run latency quantiles are summarized independently, not pooled into a combined latency histogram.",
            "Only controls with the same domain, density, mutation/query counts, seed and key encoding are paired.",
            "Process peak RSS includes the generator, oracle and harness; accelerator ownership is separately reported by the harness.",
            "Merge allocation peaks describe serial blockwise in-place rebuilding; concurrent immutable generations and reader-grace retention are not included.",
            "String keys use a supplied canonical decimal template; no discovery or acceleration of arbitrary byte strings is established.",
        ],
    }


def validate_result(result: dict, expected: dict) -> None:
    if result.get("status") != "PASS":
        raise RuntimeError(f"Harness did not report PASS: {result.get('status')!r}")
    effective = result.get("config", {})
    for name, value in expected.items():
        if effective.get(name) != value:
            raise RuntimeError(f"Configuration drift: {name} expected {value!r}, got {effective.get(name)!r}")
    for name, value in scalars(result).items():
        if name.split(".")[-1] in ("false_positives", "false_positive_count", "correctness_errors") and value:
            raise RuntimeError(f"Harness correctness failure: {name}={value}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--mode", choices=("full", "smoke"), required=True)
    parser.add_argument("--build-manifest", type=Path)
    args = parser.parse_args()
    repository = Path(__file__).resolve().parents[2]
    original_binary = args.binary.resolve(strict=True)
    output = args.output_root.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise RuntimeError(f"Refusing to overwrite nonempty packet: {output}")
    time_binary = Path("/usr/bin/time")
    if not time_binary.is_file():
        raise RuntimeError("GNU /usr/bin/time is required for per-process RSS and CPU accounting")
    sealed = output / "sealed-inputs"
    sealed.mkdir()
    binary = sealed / "research_positive_membership"
    shutil.copy2(original_binary, binary)
    identities = {"original_binary": str(original_binary), "binary_sha256": sha256(binary), "sources": {}}
    for name in SOURCE_NAMES:
        source = repository / name
        target = sealed / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
        identities["sources"][name] = sha256(target)
    if args.build_manifest:
        shutil.copy2(args.build_manifest, sealed / "build-manifest.json")
        identities["build_manifest_sha256"] = sha256(sealed / "build-manifest.json")
    cases = matrix(args.mode)
    manifest = {
        "schema": "positive-membership-research-manifest-v1",
        "created_utc": utc(),
        "mode": args.mode,
        "identity": identities,
        "runner": process_identity(os.getpid()),
        "host": host_metadata(repository),
        "external_exclusive_lock_required": LOCK_PATH,
        "matrix": cases,
        "engine_configuration_changed": False,
        "mutation_contract": "Explicit balanced, add-only, or delete-only actual changes; see each result.",
        "baseline_scope": "Bitmap controls pair only with identical mutation/query counts and seeds.",
    }
    write_json(output / "manifest.json", manifest, immutable=True)
    records = []
    started_utc = utc()
    current = {"state": "RUNNING", "started_utc": started_utc, "runner": process_identity(os.getpid()),
               "mode": args.mode, "total_cases": len(cases), "completed_cases": 0}
    write_json(output / "status.json", current)
    try:
        for index, case in enumerate(cases):
            if sha256(binary) != identities["binary_sha256"]:
                raise RuntimeError("Sealed executable changed during campaign")
            run_id = case_name(index, case)
            case_dir = output / run_id
            case_dir.mkdir()
            result_path = case_dir / "result.json"
            usage_path = case_dir / "resource-usage.json"
            argv = harness_argv(binary, case, result_path)
            time_format = ('{"peak_rss_kib":%M,"user_cpu_seconds":%U,"system_cpu_seconds":%S,'
                           '"elapsed_seconds":%e,"major_faults":%F,"minor_faults":%R,'
                           '"voluntary_context_switches":%w,"involuntary_context_switches":%c,'
                           '"exit_code":%x}')
            command = [str(time_binary), "-f", time_format, "-o", str(usage_path), *argv]
            write_json(case_dir / "manifest.json", {
                "run_id": run_id, "created_utc": utc(), "config": case,
                "command": command, "harness_command": argv,
                "binary_sha256": identities["binary_sha256"],
            }, immutable=True)
            before = time.monotonic()
            with (case_dir / "stdout.log").open("x") as stdout, (case_dir / "stderr.log").open("x") as stderr:
                process = subprocess.Popen(command, stdout=stdout, stderr=stderr, cwd=repository)
                current.update(current_run_id=run_id, current_config=case, current_started_utc=utc(),
                               current_process=process_identity(process.pid))
                write_json(output / "status.json", current)
                print(json.dumps({"event": "case_started", "run_id": run_id, "index": index + 1,
                                  "total": len(cases), "pid": process.pid}), flush=True)
                last_status = last_progress = time.monotonic()
                while process.poll() is None:
                    time.sleep(.25)
                    now = time.monotonic()
                    if now - last_status >= 2:
                        current.update(current_process=process_identity(process.pid),
                                       current_elapsed_seconds=now - before, updated_utc=utc())
                        write_json(output / "status.json", current)
                        last_status = now
                    if now - last_progress >= 40:
                        print(json.dumps({"event": "case_progress", "run_id": run_id,
                                          "elapsed_seconds": now - before}), flush=True)
                        last_progress = now
            elapsed = time.monotonic() - before
            if process.returncode:
                raise RuntimeError(f"{run_id} exited {process.returncode}; see {case_dir / 'stderr.log'}")
            result = json.loads(result_path.read_text())
            validate_result(result, case)
            usage = json.loads(usage_path.read_text())
            record = {"run_id": run_id, "config": case, "result": result,
                      "resource_usage": usage, "elapsed_seconds": elapsed}
            records.append(record)
            write_json(case_dir / "accepted.json", record, immutable=True)
            current.update(completed_cases=len(records), last_completed_run_id=run_id, updated_utc=utc())
            write_json(output / "status.json", current)
            print(json.dumps({"event": "case_complete", "run_id": run_id, "status": "PASS",
                              "elapsed_seconds": elapsed, "peak_rss_kib": usage["peak_rss_kib"]}), flush=True)
        summary = summarize(records)
        write_json(output / "summary.json", summary, immutable=True)
        current.update(state="COMPLETE", status="PASS", finished_utc=utc(), current_run_id=None,
                       current_process=None, summary=str(output / "summary.json"))
        write_json(output / "status.json", current)
        print(json.dumps({"event": "complete", "status": "PASS", "cases": len(records),
                          "summary": str(output / "summary.json")}), flush=True)
        return 0
    except BaseException as error:
        current.update(state="FAILED", status="FAIL", finished_utc=utc(), error=repr(error))
        write_json(output / "status.json", current)
        raise


if __name__ == "__main__":
    sys.exit(main())
