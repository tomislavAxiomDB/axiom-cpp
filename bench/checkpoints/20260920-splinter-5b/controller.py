#!/usr/bin/env python3
"""One-shot detached 96-client Splinter 5B A rerun; old B--F cancelled."""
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

from validate import ARENA_GIB, CACHE_MIB, OPERATIONS, ORDER, RECORDS, profile

ROOT = pathlib.Path(__file__).resolve().parent
REPO = pathlib.Path("/home/ubuntu/axiom-main")
ENGINE = pathlib.Path("/mnt/nvme1/splinter-threads128-file-c-engine.TvXTV1us")
SOURCE = pathlib.Path("/mnt/nvme1/splinter-threads128.fQL9ixue")
SWEEP = pathlib.Path("/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI")
OLD = pathlib.Path("/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm")
LEGACY = pathlib.Path("/home/ubuntu/axiom-splinter-tight-5b.20260920.TQYD0qNS")
IDENTITY_FIELDS = ("service_pid", "service_start_ticks", "ycsb_pid", "ycsb_start_ticks", "wrapper_pid")
RUN_ORDER = "A"
STOP_REQUEST_UTC = "2026-09-20T16:51:12Z"
STOP_FILE = "stop-request-20260920T165112Z.env"
BINARY_SHA = "382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f"
LIBRARY_SHA = "f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def utc():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def command(*args, cwd=None):
    run = subprocess.run(args, cwd=cwd, capture_output=True, text=True)
    require(run.returncode == 0, f"command failed: {args!r}\n{run.stderr[-4000:]}\n{run.stdout[-4000:]}")
    return run.stdout.strip()


def fields(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)


def live(unit):
    return dict(line.split("=", 1) for line in command(
        "systemctl", "--user", "show", unit, "-p", "ActiveState", "-p", "MainPID").splitlines())


def new(path, contents):
    with path.open("x") as stream:
        stream.write(contents)


def hashes(directory, names, manifest):
    new(directory / manifest, command("sha256sum", *names, cwd=directory) + "\n")


def publish(state, **details):
    data = {"state": state, "updated_utc": utc(), "controller_pid": os.getpid(), **details}
    path = ROOT / "campaign-status.json.tmp"
    path.write_text(json.dumps(data, indent=2) + "\n")
    path.replace(ROOT / "campaign-status.json")


def validate_plan(config):
    require(config["order"] == list(RUN_ORDER) and
            config["operations"] == {w: OPERATIONS[w] for w in RUN_ORDER},
            "operation counts/order changed")
    require(config["records"] == RECORDS and config["cache_mib"] == CACHE_MIB and
            config["arena_gib"] == ARENA_GIB, "tight resource settings changed")
    require(config["run_clients"] == 96 and all(profile(w)[0] == 96 for w in ORDER),
            "all scored workloads must have 96 clients")
    require(config["binary_sha256"] == BINARY_SHA and config["library_sha256"] == LIBRARY_SHA,
            "unqualified engine build")
    require(re.fullmatch(r"[A-Za-z0-9]{8}", config["tag"]), "invalid tag")
    require(config["unit"] == f"axiom-ycsb-splinter-96-tight-rerun-5b-20260920-{config['tag']}.service",
            "controller unit mismatch")
    require(set(config["baselines"]) == set(RUN_ORDER), "wrong baseline set")
    require(config["initial_predecessor"] == str(LEGACY / "runs/B") and
            config["initial_predecessor_unit"] ==
            "axiom-ycsb-postload-splinter-tight-b-5b-20260920-TQYD0qNS.service" and
            config["legacy_controller_unit"] ==
            "axiom-ycsb-splinter-tight-sweep-5b-20260920-TQYD0qNS.service",
            "initial predecessor is not the bound legacy B")
    for key in IDENTITY_FIELDS:
        require(config["initial_predecessor_identity"].get(key, "").isdigit() and
                int(config["initial_predecessor_identity"][key]) > 0,
                "missing initial predecessor identity " + key)
    for key in ("legacy_controller_pid",):
        require(config.get(key, "").isdigit() and int(config[key]) > 0,
                "missing legacy controller identity " + key)
    require(re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ",
                         config["initial_predecessor_started_utc"]), "missing predecessor start time")
    require(config["initial_predecessor_outcome"] == "user_cancelled" and
            config["stop_request_utc"] == STOP_REQUEST_UTC, "missing explicit cancellation binding")


def cancelled_fields(status, request, config):
    require(status.get("unit") == config["initial_predecessor_unit"] and
            status.get("result_dir") == config["initial_predecessor"] and
            status.get("started_utc") == config["initial_predecessor_started_utc"] and
            all(status.get(k) == config["initial_predecessor_identity"][k] for k in IDENTITY_FIELDS),
            "cancelled predecessor identity changed")
    require(status.get("state") == "FAILED" and status.get("exit") == "143" and
            status.get("permission_restore") == "PASS" and status.get("validation") != "PASS",
            "predecessor is not an explicitly cancelled, restored, unscored run")
    require(request.get("stop_request_utc") == config["stop_request_utc"] and
            status["started_utc"] <= request["stop_request_utc"] <= status.get("finished_utc", ""),
            "stop request does not cover this run")
    pairs = {"expected_unit": "unit", "expected_main_pid": "service_pid",
             "expected_service_start_ticks": "service_start_ticks", "expected_ycsb_pid": "ycsb_pid",
             "expected_ycsb_start_ticks": "ycsb_start_ticks"}
    require(all(request.get(k) == status[v] for k, v in pairs.items()) and
            request.get("tracked_status") == str(pathlib.Path(config["initial_predecessor"]) /
                                                 "tracked-service.status"), "stop identity mismatch")


def verify_cancelled(config):
    directory = pathlib.Path(config["initial_predecessor"])
    require(directory == LEGACY / "runs/B" and directory.resolve() == directory and
            not directory.is_symlink(), "aliased cancelled predecessor")
    status = fields(directory / "tracked-service.status")
    cancelled_fields(status, fields(directory / STOP_FILE), config)
    for unit in (status["unit"], config["legacy_controller_unit"]):
        require(live(unit) == {"MainPID": "0", "ActiveState": "inactive"}, "old service still active")
    for pid in [status[k] for k in ("service_pid", "ycsb_pid", "wrapper_pid")] + [config["legacy_controller_pid"]]:
        require(not pathlib.Path("/proc", pid).exists(), "old process still present")
    legacy_state = json.loads((LEGACY / "campaign-status.json").read_text())
    require(legacy_state["state"] == "HALTED" and legacy_state["active_arm"] == "B" and
            str(legacy_state["controller_pid"]) == config["legacy_controller_pid"] and
            set(legacy_state["completed"]) == {"A"} and (LEGACY / "STOP_AFTER_CURRENT").is_file(),
            "old queue is not cancelled at B")
    for name in ("input.sha256", "manifest.sha256", "cancelled-results.sha256"):
        command("sha256sum", "-c", name, cwd=directory)
    report = json.loads((directory / "cancellation.json").read_text())
    require(report["state"] == "CANCELLED_BY_USER" and report["scored"] is False and
            report["stop_request_utc"] == STOP_REQUEST_UTC and report["unit"] == status["unit"] and
            str(report["service_pid"]) == status["service_pid"], "missing cancellation evidence")
    return status, report


def terminal_fields(status, unit):
    require(status.get("unit") == unit and status.get("state") == "EXITED" and
            status.get("exit") == "0" and status.get("validation") == "PASS" and
            status.get("permission_restore") == "PASS", "unvalidated predecessor")
    for key in IDENTITY_FIELDS:
        require(status.get(key, "").isdigit() and int(status[key]) > 0, "missing identity " + key)
    return status


def verify_completed(directory, unit, letter=None):
    require(directory.is_dir() and directory.resolve() == directory and not directory.is_symlink(),
            "aliased predecessor")
    status = terminal_fields(fields(directory / "tracked-service.status"), unit)
    require(status.get("result_dir") == str(directory), "result identity mismatch")
    require(live(unit) == {"MainPID": "0", "ActiveState": "inactive"}, "predecessor service not inactive")
    for key in ("service_pid", "ycsb_pid", "wrapper_pid"):
        require(not pathlib.Path("/proc", status[key]).exists(), "predecessor process still present")
    for name in ("input.sha256", "manifest.sha256", "completed-results.sha256"):
        command("sha256sum", "-c", name, cwd=directory)
    summary = json.loads((directory / "summary.json").read_text())
    require(summary["validation"] == "PASS" and summary["records"] == RECORDS,
            "invalid predecessor summary")
    if letter is not None:
        require(summary["engine"] == "splinter" and summary["workload"] == letter and
                summary["transactions"] == OPERATIONS[letter] and
                summary["cache_capacity_bytes"] == CACHE_MIB * 2**20 and
                summary["arena_bytes"] == ARENA_GIB * 2**30 and
                summary["metrics"]["Run threads"] == 96 and
                summary["qualification_only"] is False, "completed Splinter arm mismatch")
    return status, summary


def prepare(destination):
    destination = destination.absolute()
    require(destination.parent == pathlib.Path("/home/ubuntu") and
            re.fullmatch(r"axiom-splinter-96-tight-5b\.20260920\.[A-Za-z0-9]{8}", destination.name),
            "expected fresh root-filesystem campaign path")
    require(destination.is_dir() and destination.resolve() == destination and not any(destination.iterdir()),
            "campaign directory must exist and be empty")
    require(shutil.disk_usage(destination).free > 2 * 2**30, "insufficient root space")
    command("sha256sum", "-c", "frozen.sha256", cwd=ENGINE)
    tag = destination.name.rsplit(".", 1)[1]
    (destination / "runs").mkdir()
    (destination / "provenance").mkdir()
    (destination / "qualification").mkdir()
    for name in ("controller.py", "runner.sh", "validate.py", "test_gates.py", "qualify.py", "README.md"):
        shutil.copy2(ROOT / name, destination / name)
    for name in ("sample_process_system_io.sh", "stop_tracked_ycsb_run.sh", "validate_ycsb_5b.py"):
        shutil.copy2(REPO / "bench" / name, destination / name)
    shutil.copy2(REPO / "bench/checkpoints/20260919-young-run/progress.py", destination / "progress.py")
    for name in ("ycsb", "libsplinterdb.so"):
        shutil.copy2(ENGINE / name, destination / name)
    shutil.copy2(ENGINE / "workload", destination / "workload.properties")
    for name in ("packet.env", "frozen.sha256"):
        shutil.copy2(ENGINE / name, destination / "provenance" / ("engine-" + name))
    command("tar", "-C", str(SOURCE), "-czf", str(destination / "provenance/frozen-source.tar.gz"),
            "source", "ycsb-source", "tests", "threads128.patch", "packet.env")
    for name in ("platform-release.log", "quick.log", "task-system.log", "exact-values-final.log",
                 "phase-integration.log", "phase-lifecycle.log"):
        shutil.copy2(SOURCE / name, destination / "qualification" / ("inherited-" + name))
    predecessor = LEGACY / "runs/B"
    prior = fields(predecessor / "tracked-service.status")
    legacy_plan = json.loads((LEGACY / "campaign.json").read_text())
    legacy_state = json.loads((LEGACY / "campaign-status.json").read_text())
    legacy_pid = str(legacy_state["controller_pid"])
    require(live(legacy_plan["unit"]) == {"MainPID": "0", "ActiveState": "inactive"},
            "legacy controller still active")
    require(prior["state"] == "FAILED" and legacy_state["active_arm"] == "B" and
            live(prior["unit"]) == {"MainPID": "0", "ActiveState": "inactive"},
            "expected cancelled legacy B")
    require((LEGACY / "STOP_AFTER_CURRENT").is_file(), "legacy queue must stop after B")
    command("sha256sum", "-c", "campaign-inputs.sha256", cwd=LEGACY)
    command("sha256sum", "-c", "input.sha256", cwd=predecessor)
    command("sha256sum", "-c", "manifest.sha256", cwd=predecessor)
    shutil.copy2(predecessor / "tracked-service.status", destination / "provenance/predecessor-at-queue-time.status")
    shutil.copy2(LEGACY / "campaign-status.json", destination / "provenance/legacy-at-queue-time.json")
    baselines = {}
    suffixes = {"A": "g9bTpSAW", "B": "kbSSrx7q", "C": "eWWiwtyz", "D": "WC2mWXi5",
                "E": "PLBYHBHV", "F": "hGE2ythu"}
    for letter in RUN_ORDER:
        axiom = SWEEP / "runs" / letter if letter != "E" else pathlib.Path(
            "/home/ubuntu/axiom-scan-bottom-e-5b.20260920.RnXsYe4R")
        baselines[letter] = {"axiom": str(axiom / "summary.json"),
                             "rocks": str(OLD / "runs" / f"rocks-{letter}.{suffixes[letter]}" / "summary.json")}
    config = {"order": list(RUN_ORDER), "records": RECORDS,
              "operations": {w: OPERATIONS[w] for w in RUN_ORDER},
              "cache_mib": CACHE_MIB, "arena_gib": ARENA_GIB, "run_clients": 96, "tag": tag,
              "unit": f"axiom-ycsb-splinter-96-tight-rerun-5b-20260920-{tag}.service",
              "binary_sha256": BINARY_SHA, "library_sha256": LIBRARY_SHA,
              "initial_predecessor": str(predecessor), "initial_predecessor_unit": prior["unit"],
              "initial_predecessor_identity": {k: prior[k] for k in IDENTITY_FIELDS},
              "initial_predecessor_started_utc": prior["started_utc"],
              "legacy_controller_unit": legacy_plan["unit"], "legacy_controller_pid": legacy_pid,
              "initial_predecessor_outcome": "user_cancelled", "stop_request_utc": STOP_REQUEST_UTC,
              "baselines": baselines, "prepared_utc": utc()}
    validate_plan(config)
    verify_cancelled(config)
    new(destination / "campaign.json", json.dumps(config, indent=2) + "\n")
    hashes(destination, [p for b in baselines.values() for p in b.values()], "baselines.sha256")
    hashes(destination, [str(LEGACY / "STOP_AFTER_CURRENT"), str(LEGACY / "campaign-inputs.sha256"),
                         str(LEGACY / "campaign-status.json"), str(predecessor / "cancelled-results.sha256"),
                         str(predecessor / STOP_FILE), str(predecessor / "input.sha256"),
                         str(predecessor / "manifest.sha256")],
           "initial-predecessor-inputs.sha256")
    frozen = [p.relative_to(destination).as_posix() for p in sorted(destination.rglob("*")) if p.is_file()]
    hashes(destination, frozen, "campaign-inputs.sha256")
    print(json.dumps({"prepared": str(destination), "unit": config["unit"]}, indent=2))


def prepare_arm(config, letter, predecessor, prior):
    result = ROOT / "runs" / letter
    result.mkdir()  # No implicit overwrite, retry, or replacement launch.
    unit = f"axiom-ycsb-postload-splinter-96-tight-{letter.lower()}-5b-20260920-{config['tag']}.service"
    names = ("runner.sh", "validate.py", "validate_ycsb_5b.py", "progress.py", "sample_process_system_io.sh",
             "workload.properties")
    for name in names:
        shutil.copy2(ROOT / name, result / name)
    for name in ("ycsb", "libsplinterdb.so"):
        os.link(ROOT / name, result / name)
    identity = {"unit": unit, "workload": letter, "expected_binary_sha256": BINARY_SHA,
                "expected_library_sha256": LIBRARY_SHA, "predecessor": str(predecessor),
                "campaign_root": str(ROOT), "prior_outcome": "user_cancelled",
                "prior_unit": prior["unit"], "prior_service_pid": prior["service_pid"],
                "prior_service_ticks": prior["service_start_ticks"], "prior_ycsb_pid": prior["ycsb_pid"],
                "prior_ycsb_ticks": prior["ycsb_start_ticks"], "prior_wrapper_pid": prior["wrapper_pid"],
                "discard_bytes": str(ARENA_GIB * 2**30)}
    new(result / "run-identity.env", "".join(f"{k}={shlex.quote(v)}\n" for k, v in identity.items()))
    hashes(result, [str(predecessor / name) for name in (
        "tracked-service.status", "run-identity.env", "cancellation.json", "cancelled-results.sha256", STOP_FILE)],
        "predecessor.sha256")
    hashes(result, [*names, "ycsb", "libsplinterdb.so", "run-identity.env", "predecessor.sha256"], "input.sha256")
    new(result / "launch.json", json.dumps({"unit": unit, "result_dir": str(result),
        "workload": letter, "predecessor": str(predecessor), "requested_utc": utc()}, indent=2) + "\n")
    return result, unit


def compare(config, letter, result, candidate):
    comparisons = {}
    for engine, filename in config["baselines"][letter].items():
        base = json.loads(pathlib.Path(filename).read_text())
        require(base["validation"] == "PASS" and base["records"] == RECORDS and
                base["workload"] == letter and base["transactions"] == OPERATIONS[letter], "baseline mismatch")
        sm, bm = candidate["metrics"], base["metrics"]
        comparisons[engine] = {"baseline": filename,
            "throughput_ratio": sm["Run throughput(ops/sec)"] / bm["Run throughput(ops/sec)"],
            "splinter_txn_s": sm["Run throughput(ops/sec)"], "baseline_txn_s": bm["Run throughput(ops/sec)"],
            "splinter_end_to_end_phases_sec": sm["End-to-end phases(sec)"],
            "baseline_end_to_end_phases_sec": sum(bm[k] for k in (
                "Load runtime(sec)", "Run runtime(sec)", "Run cleanup(sec)")),
            "splinter_load_run_clients": [sm["Load threads"], sm["Run threads"]],
            "baseline_load_run_clients": [bm["Load threads"], bm["Run threads"]],
            "cache_note": "Splinter 6 GiB unified pool; baseline 64 KiB data cache plus separate metadata",
            "splinter_peak_rss_kib": candidate["whole_process_resources"]["Maximum resident set size (kbytes)"],
            "baseline_peak_rss_kib": base["whole_process_resources"]["Maximum resident set size (kbytes)"]}
    new(result / "comparison.json", json.dumps(comparisons, indent=2) + "\n")
    hashes(result, ["comparison.json"], "comparison-results.sha256")
    return comparisons


def main(check_only=False):
    config = json.loads((ROOT / "campaign.json").read_text())
    validate_plan(config)
    command("sha256sum", "-c", "campaign-inputs.sha256", cwd=ROOT)
    command("sha256sum", "-c", "baselines.sha256", cwd=ROOT)
    qualification = json.loads((ROOT / "qualification/fresh-result.json").read_text())
    require(qualification.get("validation") == "PASS" and qualification.get("qualification_only") is True
            and qualification.get("run_clients") == 96 and
            set(qualification.get("arms", {})) == set(RUN_ORDER), "missing fresh correctness qualification")
    command("sha256sum", "-c", "fresh-results.sha256", cwd=ROOT / "qualification")
    predecessor = pathlib.Path(config["initial_predecessor"])
    command("sha256sum", "-c", "initial-predecessor-inputs.sha256", cwd=ROOT)
    prior, _ = verify_cancelled(config)
    if check_only:
        print(json.dumps({"validation": "PASS", "order": config["order"], "operations": config["operations"],
                          "run_clients": 96,
                          "cache_mib": CACHE_MIB, "arena_gib": ARENA_GIB,
                          "predecessor": str(predecessor)}, indent=2))
        return
    require(live(config["unit"])["MainPID"] == str(os.getpid()), "controller process identity")
    require(not (ROOT / "campaign-status.json").exists(), "already launched; automatic resume disabled")
    completed, active = {}, {}
    with (ROOT / "campaign.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            for letter in RUN_ORDER:
                if (ROOT / "STOP_AFTER_CURRENT").exists():
                    publish("STOPPED_AFTER_CURRENT", completed=completed)
                    return
                prior, _ = verify_cancelled(config)
                result, unit = prepare_arm(config, letter, predecessor, prior)
                active = {"active_arm": letter, "result_dir": str(result), "unit": unit,
                          "tracked_status": str(result / "tracked-service.status")}
                publish("LAUNCHING", completed=completed, **active)
                require(live(unit) == {"MainPID": "0", "ActiveState": "inactive"}, "child unit exists")
                command("systemd-run", "--user", "--quiet", "--collect", f"--unit={unit}",
                        "--property=Type=exec", "--property=KillMode=control-group",
                        "--property=TimeoutStopSec=30s", "--property=LimitNOFILE=1048576", "--property=LimitCORE=0",
                        f"--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop",
                        "/usr/bin/bash", str(result / "runner.sh"), "--inside")
                new(result / "service-properties.txt", command("systemctl", "--user", "show", unit,
                    "-p", "MemoryMax", "-p", "MemorySwapMax", "-p", "LimitNOFILE", "-p", "MainPID",
                    "-p", "ActiveState", "-p", "ExecStart") + "\n")
                print(f"{utc()} launched {letter}: {unit} result={result}", flush=True)
                while True:
                    system = live(unit)
                    if system["ActiveState"] not in ("active", "activating", "deactivating"):
                        break
                    progress = {}
                    status_path = result / "tracked-service.status"
                    if status_path.exists():
                        status = fields(status_path)
                        if "service_pid" in status:
                            require(status.get("unit") == unit and system["MainPID"] in ("0", status["service_pid"]),
                                    "active identity mismatch")
                            progress = json.loads(command("python3", str(result / "progress.py")))
                    publish("RUNNING", completed=completed, progress=progress, **active)
                    time.sleep(15)
                prior, summary = verify_completed(result, unit, letter)
                reports = compare(config, letter, result, summary)
                completed[letter] = {"result": str(result), "metrics": summary["metrics"],
                                     "comparisons": reports, "validation": "PASS"}
                publish("BETWEEN_RUNS", completed=completed, **active)
                print(f"{utc()} completed {letter}: {summary['metrics']['Run throughput(ops/sec)']} txn/s", flush=True)
                predecessor = result
            publish("COMPLETE", completed=completed)
            hashes(ROOT, ["campaign-status.json", *[f"runs/{w}/{name}" for w in RUN_ORDER for name in (
                "tracked-service.status", "summary.json", "completed-results.sha256", "comparison.json")]],
                "sweep-results.sha256")
            print(f"{utc()} COMPLETE: 96-client A rerun; no other workloads queued", flush=True)
        except Exception as exc:
            publish("HALTED", completed=completed, error=str(exc), **active)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--verify-initial-predecessor", action="store_true")
    mode.add_argument("--prepare", type=pathlib.Path, help="Stage immutable inputs in a fresh root campaign directory")
    args = parser.parse_args()
    if args.prepare:
        prepare(args.prepare)
    elif args.verify_initial_predecessor:
        plan = json.loads((ROOT / "campaign.json").read_text())
        validate_plan(plan)
        command("sha256sum", "-c", "campaign-inputs.sha256", cwd=ROOT)
        command("sha256sum", "-c", "initial-predecessor-inputs.sha256", cwd=ROOT)
        verify_cancelled(plan)
        print("Exact cancelled predecessor is inactive, preserved and safe to replace.")
    else:
        main(args.check)
