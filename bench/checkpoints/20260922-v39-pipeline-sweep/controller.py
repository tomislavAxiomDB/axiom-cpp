#!/usr/bin/env python3
"""Detached serial V39 1x/4x/8x memory candidate queue; no retries, stops or engine edits.

Each child is a separately tracked service using the existing raw-device runner.
The queue advances only after exact completion, validation, permission restoration
and hashes. A failed/ambiguous child ends the queue without launching a successor.
Only the child runner can discard its fully validated predecessor's raw scratch.
"""
import argparse
import datetime
import fcntl
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import time

from arm import BINARY_SHA, MEMTABLE, PIPELINE, transform_runner

ROOT = pathlib.Path(__file__).resolve().parent
ORDER = ("1x", "4x", "8x")
EXPECTED_COUNTS = {arm: 1_000_000_000 for arm in ORDER}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def command(*args, cwd=None):
    result = subprocess.run(args, cwd=cwd, text=True, capture_output=True)
    require(result.returncode == 0,
            f"command failed ({result.returncode}): {args!r}\n{result.stderr[-4000:]}\n{result.stdout[-4000:]}")
    return result.stdout.strip()


def fields(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)


def live(unit):
    return dict(line.split("=", 1) for line in command(
        "systemctl", "--user", "show", unit, "-p", "ActiveState", "-p", "MainPID").splitlines())


def publish(state, **details):
    data = {"state": state, "updated_utc": utc(), "controller_pid": os.getpid(), **details}
    temporary = ROOT / "campaign-status.json.tmp"
    temporary.write_text(json.dumps(data, indent=2) + "\n")
    temporary.replace(ROOT / "campaign-status.json")


def validate_plan(config):
    require(config["order"] == list(ORDER), "memory order must be 1x, 4x, 8x")
    require(config["operations"] == EXPECTED_COUNTS, "unauthorized operation counts")
    require(config["records"] == 5_000_000_000 and config["cache_bytes"] == 65536,
            "record/cache settings changed")
    require(config["memtable_bytes"] == MEMTABLE and config["pipeline_bytes"] == PIPELINE,
            "both memory budgets must use the requested multiplier")
    require(config["version"] == "V39" and config["workload"] == "A", "wrong implementation/workload")
    require(re.fullmatch(r"[0-9a-f]{40}", config["source_commit"]), "invalid source commit")
    require(re.fullmatch(r"[A-Za-z0-9]{8}", config["tag"]), "bad campaign tag")
    require(config["unit"] == f"axiom-ycsb-v39-pipeline-sweep-5b-20260922-{config['tag']}.service",
            "controller unit mismatch")
    require(config["binary_sha256"] == BINARY_SHA, "not the measured V39 binary")
    require(set(config["baselines"]) == set(ORDER), "missing comparison baseline")
    for arm in ORDER:
        require(set(config["baselines"][arm]) == {"2x"}, "reuse only the completed 2x control")

def terminal_fields(status, expected_unit):
    require(status.get("unit") == expected_unit, "predecessor unit changed")
    require(status.get("state") == "EXITED" and status.get("exit") == "0" and
            status.get("validation") == "PASS" and status.get("permission_restore") == "PASS",
            "predecessor did not complete and validate")
    for key in ("service_pid", "service_start_ticks", "ycsb_pid", "ycsb_start_ticks", "wrapper_pid"):
        require(status.get(key, "").isdigit() and int(status[key]) > 0,
                f"missing/invalid predecessor identity: {key}")
    return status


def verify_completed(directory, expected_unit, letter=None):
    require(directory.is_dir() and directory.resolve() == directory and not directory.is_symlink(),
            "aliased/missing predecessor")
    status = terminal_fields(fields(directory / "tracked-service.status"), expected_unit)
    require(status.get("result_dir") == str(directory), "predecessor result path changed")
    require(live(expected_unit) == {"MainPID": "0", "ActiveState": "inactive"},
            "predecessor unit still active/failed")
    for key in ("service_pid", "ycsb_pid", "wrapper_pid"):
        require(not pathlib.Path("/proc", status[key]).exists(), "predecessor process still present")
    for manifest in ("input.sha256", "manifest.sha256", "completed-results.sha256"):
        command("sha256sum", "-c", manifest, cwd=directory)
    summary = json.loads((directory / "summary.json").read_text())
    require(summary["validation"] == "PASS" and summary["records"] == 5_000_000_000 and
            summary["cache_capacity_bytes"] == 65536, "predecessor summary mismatch")
    if letter is not None:
        require(summary["workload"] == "A" and
                summary["transactions"] == EXPECTED_COUNTS[letter], "completed arm mismatch")
    return status, summary


def write_new(path, contents):
    with path.open("x") as stream:
        stream.write(contents)


def prepare_arm(config, letter, predecessor, prior):
    result = ROOT / "runs" / letter
    result.mkdir()  # No implicit reuse, overwrite or retry of an earlier launch.
    unit = f"axiom-ycsb-postload-v39-{letter}-axiom-a-5b-20260922-{config['tag']}.service"
    write_new(result / "runner.sh", transform_runner((ROOT / "runner.sh").read_text(), letter))
    for name in ("progress.py", "validate.py", "sample_process_system_io.sh",
                 "verify_fold_policy.py", "stop_tracked_ycsb_run.sh", "source-commit.txt", "gates.log"):
        shutil.copy2(ROOT / name, result / name)
    os.link(ROOT / "source.tar.gz", result / "source.tar.gz")
    os.link(ROOT / "ycsb", result / "ycsb")
    identity = {
        "unit": unit, "workload": "A", "expected_binary_sha256": config["binary_sha256"],
        "implementation_version": "V39", "source_commit": config["source_commit"],
        "memtable_multiplier": letter[:-1],
        "predecessor": str(predecessor), "prior_unit": prior["unit"],
        "prior_service_pid": prior["service_pid"], "prior_service_ticks": prior["service_start_ticks"],
        "prior_ycsb_pid": prior["ycsb_pid"], "prior_ycsb_ticks": prior["ycsb_start_ticks"],
        "predecessor_terminal_kind": "completed",
    }
    write_new(result / "run-identity.env", "".join(
        f"{key}={shlex.quote(value)}\n" for key, value in identity.items()))
    write_new(result / "decision-record.md",
              f"# Authorized V39 {letter} all-around memory candidate\n\n"
              f"Fresh 5B load, {EXPECTED_COUNTS[letter]} transactions, 16/96 clients, "
              f"64KiB microcache, WAL off, memtable={MEMTABLE[letter]}, pipeline={PIPELINE[letter]}. "
              "Exact 2x-tested frozen binary; no engine/harness/host edits.\n"
              f"Campaign: {ROOT}\nTerminal predecessor: {predecessor}\n"
              "All completed evidence remains on root. Only disposable predecessor raw scratch "
              "may be replaced after identity/completion/permissions/hash gates. No stop authority "
              "exists for this new launch. On failure, retain evidence and halt the queue.\n")
    write_new(result / "predecessor.sha256", command(
        "sha256sum", *(str(predecessor / name) for name in (
            "tracked-service.status", "completed-results.sha256", "summary.json", "run-identity.env"))) + "\n")
    write_new(result / "input.sha256", command(
        "sha256sum", "runner.sh", "progress.py", "validate.py", "sample_process_system_io.sh",
        "ycsb", "run-identity.env", "decision-record.md", "predecessor.sha256",
        "verify_fold_policy.py", "stop_tracked_ycsb_run.sh", "source-commit.txt", "source.tar.gz", "gates.log", cwd=result) + "\n")
    launch = {"unit": unit, "result_dir": str(result), "workload": "A", "memory_multiplier": letter,
              "memtable_bytes": MEMTABLE[letter], "pipeline_bytes": PIPELINE[letter],
              "operations": EXPECTED_COUNTS[letter], "binary_sha256": config["binary_sha256"],
              "predecessor": str(predecessor), "requested_utc": utc()}
    write_new(result / "launch.json", json.dumps(launch, indent=2) + "\n")
    return result, unit


def launch_arm(result, unit):
    require(live(unit) == {"MainPID": "0", "ActiveState": "inactive"}, "arm unit already exists")
    command("systemd-run", "--user", "--quiet", "--collect", f"--unit={unit}",
            "--property=Type=exec", "--property=KillMode=control-group",
            "--property=TimeoutStopSec=30s", "--property=LimitNOFILE=1048576",
            f"--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop",
            "/usr/bin/bash", str(result / "runner.sh"), "--inside")
    write_new(result / "service-properties.txt", command(
        "systemctl", "--user", "show", unit, "-p", "MemoryMax", "-p", "MemorySwapMax",
        "-p", "LimitNOFILE", "-p", "MainPID", "-p", "ActiveState", "-p", "ExecStart") + "\n")


def compare_completed(config, letter, result):
    reports = {}
    for name, baseline in config["baselines"][letter].items():
        path = result / f"comparison-vs-{name}.json"
        command("python3", str(ROOT / "compare_fold_policy.py"), baseline, str(result),
                "--output", str(path))
        report = json.loads(path.read_text())
        reports[name] = {key: value for key, value in report.items() if key.endswith("_ratio")}
        require(not report["candidate"]["emitted_transient_profile_checks"]["violations"],
                "emitted transient memory bound violation")
    write_new(result / "comparison-results.sha256", command(
        "sha256sum", *(f"comparison-vs-{name}.json" for name in reports), cwd=result) + "\n")
    return reports


def main(check_only=False):
    config = json.loads((ROOT / "campaign.json").read_text())
    validate_plan(config)
    command("sha256sum", "-c", "campaign-inputs.sha256", cwd=ROOT)
    require(command("sha256sum", str(ROOT / "ycsb")).split()[0] == config["binary_sha256"],
            "frozen engine hash changed")
    predecessor = pathlib.Path(config["initial_predecessor"])
    prior, _ = verify_completed(predecessor, config["initial_predecessor_unit"])
    if check_only:
        print(json.dumps({"validation": "PASS", "order": config["order"],
                          "operations": config["operations"], "predecessor": str(predecessor)}, indent=2))
        return
    require(live(config["unit"])["MainPID"] == str(os.getpid()), "controller service identity")
    require(not (ROOT / "campaign-status.json").exists(), "controller has already run; no automatic restart")
    completed = {}
    active = {}
    with (ROOT / "campaign.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            for letter in ORDER:
                prior, _ = verify_completed(predecessor, prior["unit"])
                result, unit = prepare_arm(config, letter, predecessor, prior)
                active = {"active_arm": letter, "result_dir": str(result), "unit": unit,
                          "tracked_status": str(result / "tracked-service.status")}
                publish("LAUNCHING", completed=completed, **active)
                launch_arm(result, unit)
                print(f"{utc()} launched {letter}: {unit} result={result}", flush=True)
                while True:
                    system = live(unit)
                    if system["ActiveState"] not in ("active", "activating", "deactivating"):
                        break
                    status_path = result / "tracked-service.status"
                    progress = {}
                    if status_path.exists():
                        status = fields(status_path)
                        # The shell publishes its initial status fields in order.
                        # An observer can see the file before identity is written.
                        if "service_pid" in status:
                            require(status.get("unit") == unit and
                                    system["MainPID"] in ("0", status["service_pid"]),
                                    "active service identity mismatch")
                            progress = json.loads(command("python3", str(result / "progress.py")))
                    publish("RUNNING", completed=completed, progress=progress, **active)
                    time.sleep(15)
                prior, summary = verify_completed(result, unit, letter)
                publish("VALIDATING_COMPARISON", completed=completed, **active)
                reports = compare_completed(config, letter, result)
                completed[letter] = {"result": str(result), "metrics": summary["metrics"],
                                     "comparisons": reports, "validation": "PASS"}
                publish("BETWEEN_RUNS", completed=completed, **active)
                print(f"{utc()} completed {letter}: {summary['metrics']['Run throughput(ops/sec)']} txn/s", flush=True)
                predecessor = result
            publish("COMPLETE", completed=completed)
            print(f"{utc()} COMPLETE: V39 1x, 4x, 8x", flush=True)
        except Exception as exc:
            publish("HALTED", completed=completed, error=str(exc), **active)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Read-only preflight; does not launch/discard")
    args = parser.parse_args()
    main(args.check)
