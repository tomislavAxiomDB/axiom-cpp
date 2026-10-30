#!/usr/bin/env python3
"""Export actual learned-proof traces and simulate disk-hit costs under flock.

Example (launch the wrapper in a tracked systemd user service):
  flock -n /mnt/nvme1/.axiom-benchmark.lock python3 <this-file> \
    --exporter /absolute/path/research_learned_disk_trace \
    --simulator /absolute/path/research_learned_disk_simulation.py \
    --output-root /absolute/path/new-packet --mode full

These are explicit research-fixture sizes, not Axiom engine resource settings.
Disk costs are simulated with zero data-cache capacity; no native database or
physical device-I/O benchmark is built or launched by this runner.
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
    "bench/relational/research_learned_disk_trace.cpp",
    "bench/relational/research_learned_disk_simulation.py",
    "bench/relational/test_learned_disk_simulation.py",
    "bench/relational/research_retained_learned_membership.cpp",
    "bench/relational/research_retained_learned_membership.h",
    "bench/relational/research_retained_learned_membership_tests.h",
    "bench/relational/research_learned_key_model.h",
    "bench/relational/research_learned_membership.h",
    "bench/relational/research_learned_membership_tests.h",
    "bench/relational/research_arbitrary_key_base.h",
    "bench/relational/run_learned_disk_simulation.py",
)
DEFAULT_CORPUS = Path("/usr/share/publicsuffix/public_suffix_list.dat")
DEFAULT_CORPUS_LICENSE = Path("/usr/share/doc/publicsuffix/copyright")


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


def config(dataset: str, seed: int, mutations: int = 1_000) -> dict:
    return {
        "entries": 8_000,
        "mutations": mutations,
        "merge_every": 250,
        "block_entries": 64,
        "max_key_bytes": 4_096,
        "candidate_radius": 2,
        "seed": seed,
        "dataset": dataset,
        "method": "retained",
        "degree": 3,
        "lookups_per_update": 9,
    }


def matrix(mode: str) -> list[dict]:
    cases = []
    if mode == "smoke":
        for dataset in ("nonlinear_bytes", "psl", "random_bytes"):
            case = config(dataset, SEEDS[0])
            case.update(entries=512, mutations=100, merge_every=50,
                        block_entries=32)
            cases.append(case)
        return cases
    # Rotate fixture order across seeds, keeping all seed/config pairs.
    for index, seed in enumerate(SEEDS):
        seed_cases = []
        for dataset in ("nonlinear_bytes", "psl", "random_bytes"):
            seed_cases.append(config(dataset, seed))
        if index % 2:
            seed_cases.reverse()
        cases.extend(seed_cases)
    for seed in SEEDS:
        cases.append(config("nonlinear_bytes", seed, mutations=16_000))
    return cases


def harness_argv(binary: Path, case: dict, output: Path, corpus: Path) -> list[str]:
    argv = [str(binary)]
    for name, value in case.items():
        argv.extend(("--" + name.replace("_", "-"), str(value)))
    argv.extend(("--corpus", str(corpus), "--output", str(output)))
    return argv


def case_name(index: int, case: dict) -> str:
    return (
        f"{index:03d}-{case['dataset']}-n{case['entries']}-u{case['mutations']}"
        f"-m{case['merge_every']}-b{case['block_entries']}-s{case['seed']}"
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
                metrics["simulation." + name].append(value)
            for scenario in member["result"].get("scenarios", []):
                identity = ".".join((scenario["layout"]["name"], scenario["profile"], scenario["strategy"]))
                for name, value in scalars(scenario).items():
                    metrics["scenario." + identity + "." + name].append(value)
            for name, value in scalars(member["resource_usage"]).items():
                metrics["process." + name].append(value)
            metrics["runner.elapsed_seconds"].append(member["elapsed_seconds"])
        grouped.append({
            "config": json.loads(key),
            "run_ids": [member["run_id"] for member in members],
            "seeds": [member["config"]["seed"] for member in members],
            "metrics": {name: statistics_for(values) for name, values in sorted(metrics.items())},
        })
    return {
        "schema": "learned-disk-simulation-summary-v1",
        "status": "PASS",
        "completed_cases": len(records),
        "generated_utc": utc(),
        "groups": grouped,
        "limitations": [
            "Actual model proof decisions drive an analytical cold-page disk-cost simulation, not a native database or physical device-I/O benchmark.",
            "The allocator, engine memory, workers, cache, compaction and storage configuration are untouched.",
            "Zero data-cache capacity is an analytical assumption, not an Axiom cache configuration change.",
            "Three-seed medians and ranges are descriptive; they are not significance tests.",
            "Scenarios within each trace share mutations and query identities; initial training and recurring rebuild access costs are included by the simulator.",
            "An idealized single-version record store is modeled; it is not native Axiom LSM layout, MVCC retention, concurrency or commit validation.",
            "Simulator assumptions and sensitivity arms are preserved in its sealed source and per-case output.",
            "Process peak RSS includes fixture/oracle trace generation or simulator state and is not accelerator memory ownership.",
            "All exported FK probes reference live parents; certification failures are UNKNOWN and require the modeled fallback.",
            "Actual binary keys are bounded to 4096 bytes; the learner receives key bytes, not synthetic generator parameters.",
            "The installed Public Suffix List is a real-string fixture preserved with its MPL-2.0 notice; it is not a production database trace.",
        ],
    }


def validate_digest(value: object, name: str) -> None:
    if not isinstance(value, str) or not value or len(value) > 16:
        raise RuntimeError(f"Invalid {name}")
    try:
        int(value, 16)
    except ValueError as error:
        raise RuntimeError(f"Non-hexadecimal {name}") from error


def validate_trace(path: Path, expected: dict) -> dict:
    """Stream framing/count checks without duplicating the simulator's state."""
    header = footer = None
    counts = defaultdict(int)
    profiles = defaultdict(int)
    with path.open() as source:
        for line_number, line in enumerate(source, 1):
            event = json.loads(line)
            kind = event.get("type")
            if footer is not None:
                raise RuntimeError("Trace has records following its summary")
            counts[kind] += 1
            if line_number == 1 and kind != "header":
                raise RuntimeError("Trace does not start with a header")
            if kind == "header":
                header = event
            elif kind == "summary":
                footer = event
            elif kind == "Q":
                profiles[event.get("profile")] += 1
            elif kind not in ("keys", "initial", "U", "R"):
                raise RuntimeError(f"Unknown trace event {kind!r}")
    if not header or not footer or footer.get("status") != "PASS":
        raise RuntimeError("Trace is incomplete or did not report PASS")
    expected_header = dict(expected, recent_window_mutations=expected["merge_every"], hot_percent=80)
    if header.get("config") != expected_header:
        raise RuntimeError(f"Trace configuration drift: {header.get('config')!r} != {expected_header!r}")
    expected_rebuilds = (expected["mutations"] + expected["merge_every"] - 1) // expected["merge_every"]
    expected_counts = {"header": 1, "keys": 1, "initial": 1, "summary": 1,
                       "U": expected["mutations"], "R": expected_rebuilds,
                       "Q": expected["mutations"] * expected["lookups_per_update"] * 2}
    if dict(counts) != expected_counts:
        raise RuntimeError(f"Trace event count mismatch: {dict(counts)!r}")
    expected_profiles = {name: expected["mutations"] * expected["lookups_per_update"]
                         for name in ("uniform_live", "recent_hot")}
    if dict(profiles) != expected_profiles:
        raise RuntimeError(f"Trace profile count mismatch: {dict(profiles)!r}")
    for field, expected_value in (("updates", expected_counts["U"]), ("queries", expected_counts["Q"]),
                                  ("rebuilds", expected_rebuilds), ("false_positives", 0), ("correctness_errors", 0)):
        if footer.get(field) != expected_value:
            raise RuntimeError(f"Trace summary {field} mismatch")
    for field in ("source_trace_fnv1a64", "mutation_fnv1a64", "export_query_fnv1a64"):
        validate_digest(footer.get(field), field)
    if header.get("source_trace_fnv1a64") != footer["source_trace_fnv1a64"]:
        raise RuntimeError("Source trace digest changed between header and summary")
    return {"header": header, "summary": footer, "counts": dict(counts), "profiles": dict(profiles),
            "sha256": sha256(path), "bytes": path.stat().st_size}


def validate_result(result: dict, trace: dict) -> None:
    if result.get("status") != "PASS":
        raise RuntimeError(f"Simulator did not report PASS: {result.get('status')!r}")
    if result.get("config") != trace["header"]["config"]:
        raise RuntimeError("Simulator configuration differs from exported trace")
    for field in ("source_trace_fnv1a64", "mutation_fnv1a64", "export_query_fnv1a64"):
        if result.get(field) != trace["summary"][field]:
            raise RuntimeError(f"Simulator digest mismatch: {field}")
    scenarios = result.get("scenarios")
    if not isinstance(scenarios, list) or not scenarios:
        raise RuntimeError("Simulator omitted its comparison scenarios")
    identities = [(item["layout"]["name"], item["profile"], item["strategy"]) for item in scenarios]
    if len(set(identities)) != len(identities):
        raise RuntimeError("Simulator repeated a scenario identity")
    if {item[1] for item in identities} != {"uniform_live", "recent_hot"}:
        raise RuntimeError("Simulator did not evaluate both query profiles")
    expected_identities = {(layout, profile, strategy)
                           for layout in ("key_only_lower_bound", "inline_128", "inline_128_scan_4x", "inline_128_point_2x")
                           for profile in ("uniform_live", "recent_hot")
                           for strategy in ("direct_cold", "full_scan_rebuild", "reconstruct_capture", "reconstruct_spooled_delta")}
    if set(identities) != expected_identities:
        raise RuntimeError("Simulator scenario matrix drift")
    if result.get("trace_sha256") != trace["sha256"]:
        raise RuntimeError("Simulator consumed a different exported trace")
    expected_counts = {"mutations": trace["counts"]["U"], "rebuilds": trace["counts"]["R"],
                       "queries": trace["profiles"], "scenarios": 32}
    if result.get("counts") != expected_counts:
        raise RuntimeError("Simulator counts disagree with exported trace")
    for item in scenarios:
        if item.get("probes") != trace["profiles"][item["profile"]]:
            raise RuntimeError("Simulator scenario probe count mismatch")
    for name, value in scalars(result).items():
        guarded = {"false_positives", "false_positive_count", "correctness_errors"}
        if name.split(".")[-1] in guarded and value:
            raise RuntimeError(f"Simulator correctness failure: {name}={value}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exporter", type=Path, required=True)
    parser.add_argument("--simulator", type=Path, required=True)
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--mode", choices=("full", "smoke"), required=True)
    parser.add_argument("--build-manifest", type=Path)
    parser.add_argument("--corpus", type=Path, default=DEFAULT_CORPUS)
    parser.add_argument("--corpus-license", type=Path, default=DEFAULT_CORPUS_LICENSE)
    args = parser.parse_args()
    repository = Path(__file__).resolve().parents[2]
    original_binary = args.exporter.resolve(strict=True)
    original_simulator = args.simulator.resolve(strict=True)
    if original_simulator != repository / "bench/relational/research_learned_disk_simulation.py":
        raise RuntimeError("The simulator must be the repository source sealed by this runner")
    output = args.output_root.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise RuntimeError(f"Refusing to overwrite nonempty packet: {output}")
    time_binary = Path("/usr/bin/time")
    if not time_binary.is_file():
        raise RuntimeError("GNU /usr/bin/time is required for per-process RSS and CPU accounting")
    sealed = output / "sealed-inputs"
    sealed.mkdir()
    binary = sealed / "research_learned_disk_trace"
    simulator = sealed / "bench/relational/research_learned_disk_simulation.py"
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
    data_dir = sealed / "data"
    data_dir.mkdir()
    corpus = data_dir / "public_suffix_list.dat"
    corpus_license = data_dir / "publicsuffix-copyright"
    shutil.copy2(args.corpus, corpus)
    shutil.copy2(args.corpus_license, corpus_license)
    corpus_rows = [line for line in corpus.read_bytes().splitlines()
                   if line.strip() and not line.lstrip().startswith(b"//")]
    required_corpus_rows = max((case["entries"] + case["mutations"]
                               for case in matrix(args.mode) if case["dataset"] == "psl"), default=0)
    if len(corpus_rows) != len(set(corpus_rows)) or len(corpus_rows) < required_corpus_rows:
        raise RuntimeError(f"Public Suffix List must contain at least {required_corpus_rows} distinct literal rules")
    if any(len(key) > 4096 for key in corpus_rows):
        raise RuntimeError("Corpus contains keys beyond the explicit study bound")
    identities["corpus"] = {
        "original_path": str(args.corpus.resolve()),
        "sealed_path": str(corpus),
        "sha256": sha256(corpus),
        "license_original_path": str(args.corpus_license.resolve()),
        "license_sha256": sha256(corpus_license),
        "license": "MPL-2.0",
        "upstream": "https://publicsuffix.org/",
        "installed_package": checked_capture([
            "dpkg-query", "-W", "-f=${Package}\t${Version}\t${Homepage}\n", "publicsuffix"]),
        "parsing": "Exclude blank and // comment lines; retain rule bytes and wildcard/exception markers. Harness shuffles rules by seed.",
        "distinct_rules": len(corpus_rows),
        "total_key_bytes": sum(map(len, corpus_rows)),
        "min_key_bytes": min(map(len, corpus_rows)),
        "max_key_bytes": max(map(len, corpus_rows)),
    }
    cases = matrix(args.mode)
    manifest = {
        "schema": "learned-disk-simulation-manifest-v1",
        "created_utc": utc(),
        "mode": args.mode,
        "identity": identities,
        "runner": process_identity(os.getpid()),
        "host": host_metadata(repository),
        "external_exclusive_lock_required": LOCK_PATH,
        "matrix": cases,
        "engine_configuration_changed": False,
        "simulation_scope": "Actual retained-certificate proof decisions, analytical cold pages; no native database or physical I/O benchmark.",
        "mutation_contract": "Balanced actual insertions/deletions; both uniform-live and 80%-recent-hot FK profiles use nine probes per update, with recent window equal to merge interval.",
        "fixture_internal_queries": 100000,
        "fixture_internal_queries_note": "The source fixture generator retains its default query count for its original trace digest. The exported workload uses only nine live probes per profile per mutation.",
        "baseline_scope": "All disk-cost strategies consume the same exported trace; compare within each dataset, seed, mutation count and profile.",
        "dataset_contracts": {
            "nonlinear_bytes": "Four length classes 16/64/256/4096, random literal contexts and a quadratic numeric field generated only by the fixture; learner receives actual sorted key bytes.",
            "random_bytes": "Length-clustered random-byte control: equal 16/64/256/4096-byte classes have distinct fixed first bytes; remaining bytes are uniform random.",
            "psl": "Unmodified retained Public Suffix List rule bytes; shuffle by seed and select initial/mutation corpus without domain expansion.",
        },
    }
    write_json(output / "manifest.json", manifest, immutable=True)
    records = []
    started_utc = utc()
    current = {"state": "RUNNING", "started_utc": started_utc, "runner": process_identity(os.getpid()),
               "mode": args.mode, "total_cases": len(cases), "completed_cases": 0}
    write_json(output / "status.json", current)
    def run_phase(phase: str, argv: list[str], case_dir: Path, run_id: str) -> tuple[dict, float]:
        usage_path = case_dir / f"{phase}-resource-usage.json"
        time_format = ('{"peak_rss_kib":%M,"user_cpu_seconds":%U,"system_cpu_seconds":%S,'
                       '"elapsed_seconds":%e,"major_faults":%F,"minor_faults":%R,'
                       '"voluntary_context_switches":%w,"involuntary_context_switches":%c,'
                       '"exit_code":%x}')
        command = [str(time_binary), "-f", time_format, "-o", str(usage_path), *argv]
        write_json(case_dir / f"{phase}-command.json", {"created_utc": utc(), "command": command}, immutable=True)
        before = time.monotonic()
        with (case_dir / f"{phase}-stdout.log").open("x") as stdout, (case_dir / f"{phase}-stderr.log").open("x") as stderr:
            process = subprocess.Popen(command, stdout=stdout, stderr=stderr, cwd=sealed)
            current.update(current_phase=phase, current_started_utc=utc(),
                           current_process=process_identity(process.pid))
            write_json(output / "status.json", current)
            print(json.dumps({"event": "phase_started", "run_id": run_id,
                              "phase": phase, "pid": process.pid}), flush=True)
            last_status = last_progress = time.monotonic()
            try:
                while process.poll() is None:
                    time.sleep(.25)
                    now = time.monotonic()
                    if now - last_status >= 2:
                        current.update(current_process=process_identity(process.pid),
                                       current_elapsed_seconds=now - before, updated_utc=utc())
                        write_json(output / "status.json", current)
                        last_status = now
                    if now - last_progress >= 40:
                        print(json.dumps({"event": "phase_progress", "run_id": run_id,
                                          "phase": phase, "elapsed_seconds": now - before}), flush=True)
                        last_progress = now
            except BaseException:
                process.terminate()
                process.wait()
                raise
        elapsed = time.monotonic() - before
        if process.returncode:
            raise RuntimeError(f"{run_id} {phase} exited {process.returncode}; see {case_dir / (phase + '-stderr.log')}")
        usage = json.loads(usage_path.read_text())
        if usage.get("exit_code") != 0:
            raise RuntimeError(f"{run_id} {phase} time receipt disagrees with successful exit")
        return usage, elapsed

    try:
        for index, case in enumerate(cases):
            if sha256(binary) != identities["binary_sha256"]:
                raise RuntimeError("Sealed executable changed during campaign")
            if sha256(corpus) != identities["corpus"]["sha256"]:
                raise RuntimeError("Sealed corpus changed during campaign")
            for name, expected_hash in identities["sources"].items():
                if sha256(sealed / name) != expected_hash:
                    raise RuntimeError(f"Sealed source changed during campaign: {name}")
            run_id = case_name(index, case)
            case_dir = output / run_id
            case_dir.mkdir()
            trace_path = case_dir / "trace.jsonl"
            result_path = case_dir / "result.json"
            exporter_argv = harness_argv(binary, case, trace_path, corpus)
            simulator_argv = [sys.executable, str(simulator), "--trace", str(trace_path), "--output", str(result_path)]
            write_json(case_dir / "manifest.json", {
                "run_id": run_id, "created_utc": utc(), "config": case,
                "exporter_command": exporter_argv, "simulator_command": simulator_argv,
                "binary_sha256": identities["binary_sha256"],
                "simulator_sha256": identities["sources"]["bench/relational/research_learned_disk_simulation.py"],
                "corpus_sha256": identities["corpus"]["sha256"],
            }, immutable=True)
            current.update(current_run_id=run_id, current_config=case)
            before = time.monotonic()
            exporter_usage, exporter_elapsed = run_phase("exporter", exporter_argv, case_dir, run_id)
            trace = validate_trace(trace_path, case)
            write_json(case_dir / "trace-validation.json", trace, immutable=True)
            simulator_usage, simulator_elapsed = run_phase("simulator", simulator_argv, case_dir, run_id)
            elapsed = time.monotonic() - before
            result = json.loads(result_path.read_text())
            validate_result(result, trace)
            if sha256(trace_path) != trace["sha256"]:
                raise RuntimeError("Exported trace changed during simulation")
            record = {"run_id": run_id, "config": case, "result": result,
                      "trace": trace, "resource_usage": {"exporter": exporter_usage, "simulator": simulator_usage},
                      "elapsed_seconds": elapsed,
                      "phase_elapsed_seconds": {"exporter": exporter_elapsed, "simulator": simulator_elapsed}}
            records.append(record)
            write_json(case_dir / "accepted.json", record, immutable=True)
            current.update(completed_cases=len(records), last_completed_run_id=run_id, updated_utc=utc())
            write_json(output / "status.json", current)
            print(json.dumps({"event": "case_complete", "run_id": run_id, "status": "PASS",
                              "elapsed_seconds": elapsed, "exporter_peak_rss_kib": exporter_usage["peak_rss_kib"],
                              "simulator_peak_rss_kib": simulator_usage["peak_rss_kib"]}), flush=True)
        summary = summarize(records)
        write_json(output / "summary.json", summary, immutable=True)
        current.update(state="COMPLETE", status="PASS", finished_utc=utc(), current_run_id=None,
                       current_phase=None, current_process=None, summary=str(output / "summary.json"))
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
