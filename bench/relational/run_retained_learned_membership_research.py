#!/usr/bin/env python3
"""Test retained learned generations against sealed learned-membership controls.

Example (launch the wrapper in a tracked systemd user service):
  flock -n /mnt/nvme1/.axiom-benchmark.lock python3 <this-file> \
    --binary /absolute/path/research_retained_learned_membership \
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
    "bench/relational/research_retained_learned_membership.h",
    "bench/relational/research_retained_learned_membership_tests.h",
    "bench/relational/research_retained_learned_membership.cpp",
    "bench/relational/research_learned_key_model.h",
    "bench/relational/research_learned_membership.h",
    "bench/relational/research_learned_membership_tests.h",
    "bench/relational/research_arbitrary_key_base.h",
    "bench/relational/run_retained_learned_membership_research.py",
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


def config(dataset: str, seed: int) -> dict:
    return {
        "entries": 8_000,
        "mutations": 1_000,
        "queries": 100_000,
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
            case.update(entries=512, mutations=100, queries=2_000, merge_every=50,
                        block_entries=32)
            cases.append(case)
        return cases
    # Rotate implementation order across seeds, keeping all seed/config pairs.
    for index, seed in enumerate(SEEDS):
        seed_cases = []
        for dataset in ("nonlinear_bytes", "psl", "random_bytes"):
            seed_cases.append(config(dataset, seed))
        if index % 2:
            seed_cases.reverse()
        cases.extend(seed_cases)
    return cases


def harness_argv(binary: Path, case: dict, output: Path, corpus: Path) -> list[str]:
    argv = [str(binary)]
    for name, value in case.items():
        argv.extend(("--" + name.replace("_", "-"), str(value)))
    argv.extend(("--corpus", str(corpus), "--output", str(output)))
    return argv


def case_name(index: int, case: dict) -> str:
    return (
        f"{index:03d}-{case['method']}-{case['dataset']}-n{case['entries']}"
        f"-m{case['merge_every']}-b{case['block_entries']}-d{case['degree']}-s{case['seed']}"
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


def summarize(records: list[dict], baseline_records: list[dict] | None = None) -> dict:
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
        if record["config"]["method"] == "plain":
            continue
        matching_keys = set(record["config"]) - {"method", "degree"}
        controls = records + (baseline_records or [])
        peers = [candidate["run_id"] for candidate in controls
                 if candidate["config"]["method"] == "plain"
                 and all(candidate["config"][key] == record["config"][key] for key in matching_keys)]
        certificates = [candidate["run_id"] for candidate in controls
                        if candidate["config"]["method"] == "certificate"
                        and candidate["config"]["degree"] == 3
                        and all(candidate["config"][key] == record["config"][key] for key in matching_keys)]
        paired.append({"candidate_run_id": record["run_id"],
                       "candidate_method": record["config"]["method"],
                       "matching_plain_run_ids": peers,
                       "matching_certificate_run_ids": certificates})
    return {
        "schema": "retained-learned-membership-research-summary-v1",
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
            "Only controls with identical dataset, entries, mutation/query counts, merge/block settings, key bound, candidate radius and seed are paired; method/degree may differ.",
            "Process peak RSS includes the generator, oracle and harness; accelerator ownership is separately reported by the harness.",
            "Rebuild allocation peaks describe the implemented serial learned representation/overlay; database MVCC and reader-grace retention are not established.",
            "Retained model-only generations may return UNKNOWN for present keys; retained metadata and generation growth must be charged alongside coverage.",
            "Actual binary keys are bounded to 4096 bytes; the learner receives key bytes, not synthetic generator parameters.",
            "The installed Public Suffix List is a real-string fixture preserved with its MPL-2.0 notice; it is not a production database trace.",
        ],
    }


def validate_result(result: dict, expected: dict) -> None:
    if result.get("status") != "PASS":
        raise RuntimeError(f"Harness did not report PASS: {result.get('status')!r}")
    effective = result.get("config", {})
    for name, value in expected.items():
        if effective.get(name) != value:
            raise RuntimeError(f"Configuration drift: {name} expected {value!r}, got {effective.get(name)!r}")
    trace = result.get("trace_fnv1a64")
    if not isinstance(trace, str) or not trace or len(trace) > 16:
        raise RuntimeError("Harness did not report a valid trace_fnv1a64")
    try:
        int(trace, 16)
    except ValueError as error:
        raise RuntimeError("Harness trace_fnv1a64 is not hexadecimal") from error
    for name, value in scalars(result).items():
        guarded = {"false_positives", "false_positive_count", "correctness_errors"}
        if expected["method"] not in ("certificate", "retained"):
            guarded.update(("false_negatives", "false_negatives_current_supported"))
        if name.split(".")[-1] in guarded and value:
            raise RuntimeError(f"Harness correctness failure: {name}={value}")


def validate_paired_trace(record: dict, previous: list[dict]) -> None:
    """Require identical byte-content/operation traces for the paired methods."""
    config = record["config"]
    keys = set(config) - {"method", "degree"}
    for other in previous:
        if all(other["config"][key] == config[key] for key in keys):
            if record["result"]["trace_fnv1a64"] != other["result"]["trace_fnv1a64"]:
                raise RuntimeError(f"Paired trace drift: {record['run_id']} versus {other['run_id']}")


def baseline_controls(root: Path, cases: list[dict], identities: dict) -> tuple[list[dict], dict]:
    """Load only exact paired controls from the completed, sealed first study."""
    status = json.loads((root / "status.json").read_text())
    if status.get("state") != "COMPLETE" or status.get("status") != "PASS":
        raise RuntimeError("Baseline campaign is not complete and passing")
    manifest = json.loads((root / "manifest.json").read_text())
    source_identity = manifest["identity"]
    if source_identity["corpus"]["sha256"] != identities["corpus"]["sha256"]:
        raise RuntimeError("Baseline and candidate corpus differ")
    if sha256(root / "sealed-inputs/data/public_suffix_list.dat") != source_identity["corpus"]["sha256"]:
        raise RuntimeError("Baseline sealed corpus identity mismatch")
    if sha256(root / "sealed-inputs/data/publicsuffix-copyright") != source_identity["corpus"]["license_sha256"]:
        raise RuntimeError("Baseline corpus license identity mismatch")
    if sha256(root / "sealed-inputs" / "research_learned_membership") != source_identity["binary_sha256"]:
        raise RuntimeError("Baseline executable identity mismatch")
    for name, digest in source_identity["sources"].items():
        if sha256(root / "sealed-inputs" / name) != digest:
            raise RuntimeError(f"Baseline source identity mismatch: {name}")
        if name in identities["sources"] and identities["sources"][name] != digest:
            raise RuntimeError(f"Shared model/base source changed from baseline: {name}")
    available = [json.loads(path.read_text()) for path in sorted(root.glob("*/accepted.json"))]
    selected = {}
    for case in cases:
        for method, degree in (("certificate", 3), ("plain", 0)):
            expected = dict(case, method=method, degree=degree)
            matching = [record for record in available if record["config"] == expected]
            if len(matching) != 1:
                raise RuntimeError(f"Expected one exact baseline {method} control for {case}")
            record = matching[0]
            validate_result(record["result"], expected)
            if record["resource_usage"]["exit_code"] != 0:
                raise RuntimeError("Baseline control did not exit successfully")
            raw = json.loads((root / record["run_id"] / "result.json").read_text())
            if raw != record["result"]:
                raise RuntimeError("Baseline raw/accepted result mismatch")
            selected[record["run_id"]] = record
    records = list(selected.values())
    return records, {
        "root": str(root), "binary_sha256": source_identity["binary_sha256"],
        "manifest_sha256": sha256(root / "manifest.json"),
        "summary_sha256": sha256(root / "summary.json"),
        "accepted_sha256": {record["run_id"]: sha256(root / record["run_id"] / "accepted.json")
                            for record in records},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--mode", choices=("full", "smoke"), required=True)
    parser.add_argument("--build-manifest", type=Path)
    parser.add_argument("--corpus", type=Path, default=DEFAULT_CORPUS)
    parser.add_argument("--corpus-license", type=Path, default=DEFAULT_CORPUS_LICENSE)
    parser.add_argument("--baseline-root", type=Path)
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
    binary = sealed / "research_retained_learned_membership"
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
                                for case in matrix(args.mode) if case["dataset"] == "psl"), default=1)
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
    baseline_records = []
    if args.baseline_root:
        baseline_records, identities["baseline"] = baseline_controls(
            args.baseline_root.resolve(), cases, identities)
        write_json(sealed / "baseline-controls.json", baseline_records, immutable=True)
        identities["baseline_controls_sha256"] = sha256(sealed / "baseline-controls.json")
    manifest = {
        "schema": "retained-learned-membership-research-manifest-v1",
        "created_utc": utc(),
        "mode": args.mode,
        "identity": identities,
        "runner": process_identity(os.getpid()),
        "host": host_metadata(repository),
        "external_exclusive_lock_required": LOCK_PATH,
        "matrix": cases,
        "engine_configuration_changed": False,
        "mutation_contract": "Balanced actual mutations; retain immutable generators plus revocation and append newly trained models for unmatched keys at periodic rebuild; see each result.",
        "baseline_scope": "Sealed original degree3 certificate and degree0 plain controls match every other configuration field and full-content trace.",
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
    try:
        for index, case in enumerate(cases):
            if sha256(binary) != identities["binary_sha256"]:
                raise RuntimeError("Sealed executable changed during campaign")
            if sha256(corpus) != identities["corpus"]["sha256"]:
                raise RuntimeError("Sealed corpus changed during campaign")
            run_id = case_name(index, case)
            case_dir = output / run_id
            case_dir.mkdir()
            result_path = case_dir / "result.json"
            usage_path = case_dir / "resource-usage.json"
            argv = harness_argv(binary, case, result_path, corpus)
            time_format = ('{"peak_rss_kib":%M,"user_cpu_seconds":%U,"system_cpu_seconds":%S,'
                           '"elapsed_seconds":%e,"major_faults":%F,"minor_faults":%R,'
                           '"voluntary_context_switches":%w,"involuntary_context_switches":%c,'
                           '"exit_code":%x}')
            command = [str(time_binary), "-f", time_format, "-o", str(usage_path), *argv]
            write_json(case_dir / "manifest.json", {
                "run_id": run_id, "created_utc": utc(), "config": case,
                "command": command, "harness_command": argv,
                "binary_sha256": identities["binary_sha256"],
                "corpus_sha256": identities["corpus"]["sha256"],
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
            validate_paired_trace(record, records + baseline_records)
            records.append(record)
            write_json(case_dir / "accepted.json", record, immutable=True)
            current.update(completed_cases=len(records), last_completed_run_id=run_id, updated_utc=utc())
            write_json(output / "status.json", current)
            print(json.dumps({"event": "case_complete", "run_id": run_id, "status": "PASS",
                              "elapsed_seconds": elapsed, "peak_rss_kib": usage["peak_rss_kib"]}), flush=True)
        summary = summarize(records, baseline_records)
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
