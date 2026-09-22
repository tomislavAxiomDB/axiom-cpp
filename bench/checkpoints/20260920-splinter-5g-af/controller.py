#!/usr/bin/env python3
"""Detached 5 GiB, 96-client Splinter A--F sweep after validated 6 GiB F."""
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
PRIOR_A = pathlib.Path("/home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A")
SWEEP = pathlib.Path("/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI")
OLD = pathlib.Path("/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm")
IDENTITY_FIELDS = ("service_pid", "service_start_ticks", "ycsb_pid", "ycsb_start_ticks", "wrapper_pid")
RUN_ORDER = "ABCDEF"
PRIOR_BF = pathlib.Path("/home/ubuntu/axiom-splinter-96-bf-5b.20260920.hvwwdtwt")
PRIOR_UNIT = "axiom-ycsb-splinter-96-bf-sweep-5b-20260920-hvwwdtwt.service"
PRIOR_F_UNIT = "axiom-ycsb-postload-splinter-96-bf-f-5b-20260920-hvwwdtwt.service"
INITIAL_CACHE_MIB = 6144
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
    require(config["unit"] == f"axiom-ycsb-splinter-5g-af-sweep-5b-20260920-{config['tag']}.service",
            "controller unit mismatch")
    require(set(config["baselines"]) == set(RUN_ORDER), "wrong baseline set")
    require(config["initial_predecessor"] == str(PRIOR_BF / "runs/F") and
            config["initial_predecessor_unit"] == PRIOR_F_UNIT and
            config["initial_controller_unit"] == PRIOR_UNIT and
            config["initial_controller_pid"] == "3906943",
            "initial predecessor is not the completed 6 GiB campaign F")
    require(all(set(b) == {"axiom", "rocks", "splinter_6g"} for b in config["baselines"].values()),
            "missing existing 6 GiB or competitor comparisons")
    for key in IDENTITY_FIELDS:
        require(config["initial_predecessor_identity"].get(key, "").isdigit() and
                int(config["initial_predecessor_identity"][key]) > 0,
                "missing initial predecessor identity " + key)
    for key in ("initial_controller_pid",):
        require(config.get(key, "").isdigit() and int(config[key]) > 0,
                "missing initial controller identity " + key)
    require(re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ",
                         config["initial_predecessor_started_utc"]), "missing predecessor start time")
    require(config["initial_predecessor_outcome"] == "completed" and
            "stop_request_utc" not in config, "old cancellation cannot authorize this queue")


def initial_fields(status, config):
    terminal_fields(status, config["initial_predecessor_unit"])
    require(status.get("unit") == config["initial_predecessor_unit"] and
            status.get("result_dir") == config["initial_predecessor"] and
            status.get("started_utc") == config["initial_predecessor_started_utc"] and
            all(status.get(k) == config["initial_predecessor_identity"][k] for k in IDENTITY_FIELDS),
            "completed 6 GiB F identity changed")


def verify_initial(config):
    require(live(config["initial_controller_unit"]) == {"MainPID": "0", "ActiveState": "inactive"}
            and not pathlib.Path("/proc", config["initial_controller_pid"]).exists(),
            "6 GiB controller still present")
    state = json.loads((PRIOR_BF / "campaign-status.json").read_text())
    require(state["state"] == "COMPLETE" and set(state["completed"]) == set("BCDEF") and
            str(state["controller_pid"]) == config["initial_controller_pid"],
            "6 GiB B--F campaign is not complete")
    for root in (PRIOR_A, PRIOR_BF):
        command("sha256sum", "-c", "campaign-inputs.sha256", cwd=root)
        command("sha256sum", "-c", "sweep-results.sha256", cwd=root)
    for letter in "BCDEF":
        directory = PRIOR_BF / "runs" / letter
        unit = f"axiom-ycsb-postload-splinter-96-bf-{letter.lower()}-5b-20260920-hvwwdtwt.service"
        status, summary = verify_completed(directory, unit, letter, INITIAL_CACHE_MIB)
        command("sha256sum", "-c", "comparison-results.sha256", cwd=directory)
    verify_completed(PRIOR_A / "runs/A",
                     "axiom-ycsb-postload-splinter-96-tight-a-5b-20260920-1gqnJn4A.service",
                     "A", INITIAL_CACHE_MIB)
    command("sha256sum", "-c", "comparison-results.sha256", cwd=PRIOR_A / "runs/A")
    # F was the final loop iteration; bind its exact completed process identity.
    initial_fields(status, config)
    return status, summary


def predecessor_for(config, letter):
    require(letter in RUN_ORDER, "unrequested workload")
    if letter == "A":
        return pathlib.Path(config["initial_predecessor"]), config["initial_predecessor_unit"], "F"
    previous = RUN_ORDER[RUN_ORDER.index(letter) - 1]
    return (ROOT / "runs" / previous,
            f"axiom-ycsb-postload-splinter-5g-af-{previous.lower()}-5b-20260920-{config['tag']}.service",
            previous)


def verify_arm_predecessor(config, letter):
    directory, unit, previous = predecessor_for(config, letter)
    status, summary = verify_initial(config) if letter == "A" else verify_completed(directory, unit, previous)
    return directory, status, summary


def terminal_fields(status, unit):
    require(status.get("unit") == unit and status.get("state") == "EXITED" and
            status.get("exit") == "0" and status.get("validation") == "PASS" and
            status.get("permission_restore") == "PASS", "unvalidated predecessor")
    for key in IDENTITY_FIELDS:
        require(status.get(key, "").isdigit() and int(status[key]) > 0, "missing identity " + key)
    return status


def verify_completed(directory, unit, letter=None, cache_mib=CACHE_MIB):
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
                summary["cache_capacity_bytes"] == cache_mib * 2**20 and
                summary["arena_bytes"] == ARENA_GIB * 2**30 and
                summary["metrics"]["Run threads"] == 96 and
                summary["qualification_only"] is False, "completed Splinter arm mismatch")
    return status, summary


def prepare(destination):
    destination = destination.absolute()
    require(destination.parent == pathlib.Path("/home/ubuntu") and
            re.fullmatch(r"axiom-splinter-5g-af-5b\.20260920\.[A-Za-z0-9]{8}", destination.name),
            "expected fresh root-filesystem campaign path")
    require(destination.is_dir() and destination.resolve() == destination and not any(destination.iterdir()),
            "campaign directory must exist and be empty")
    require(shutil.disk_usage(destination).free > 2 * 2**30, "insufficient root space")
    command("sha256sum", "-c", "campaign-inputs.sha256", cwd=PRIOR_A)
    tag = destination.name.rsplit(".", 1)[1]
    (destination / "runs").mkdir()
    (destination / "provenance").mkdir()
    (destination / "qualification").mkdir()
    for name in ("controller.py", "runner.sh", "validate.py", "test_gates.py", "qualify.py", "README.md"):
        shutil.copy2(ROOT / name, destination / name)
    for name in ("sample_process_system_io.sh", "stop_tracked_ycsb_run.sh", "validate_ycsb_5b.py"):
        shutil.copy2(ROOT / name, destination / name)
    shutil.copy2(ROOT / "progress.py", destination / "progress.py")
    for name in ("ycsb", "libsplinterdb.so"):
        shutil.copy2(PRIOR_A / name, destination / name)
    shutil.copy2(PRIOR_A / "workload.properties", destination / "workload.properties")
    for name in ("engine-packet.env", "engine-frozen.sha256", "frozen-source.tar.gz"):
        shutil.copy2(PRIOR_A / "provenance" / name, destination / "provenance" / name)
    for name in ("platform-release.log", "quick.log", "task-system.log", "exact-values-final.log",
                 "phase-integration.log", "phase-lifecycle.log"):
        shutil.copy2(PRIOR_A / "qualification" / ("inherited-" + name),
                     destination / "qualification" / ("inherited-" + name))
    predecessor = PRIOR_BF / "runs/F"
    prior = fields(predecessor / "tracked-service.status")
    initial_plan = json.loads((PRIOR_BF / "campaign.json").read_text())
    initial_state = json.loads((PRIOR_BF / "campaign-status.json").read_text())
    shutil.copy2(predecessor / "tracked-service.status", destination / "provenance/predecessor-at-preparation.status")
    shutil.copy2(PRIOR_BF / "campaign-status.json", destination / "provenance/prior-6g-completed.json")
    baselines = {}
    suffixes = {"A": "g9bTpSAW", "B": "kbSSrx7q", "C": "eWWiwtyz", "D": "WC2mWXi5",
                "E": "PLBYHBHV", "F": "hGE2ythu"}
    for letter in RUN_ORDER:
        axiom = SWEEP / "runs" / letter if letter != "E" else pathlib.Path(
            "/home/ubuntu/axiom-scan-bottom-e-5b.20260920.RnXsYe4R")
        baselines[letter] = {"axiom": str(axiom / "summary.json"),
                             "rocks": str(OLD / "runs" / f"rocks-{letter}.{suffixes[letter]}" / "summary.json"),
                             "splinter_6g": str((PRIOR_A if letter == "A" else PRIOR_BF) /
                                                "runs" / letter / "summary.json")}
    config = {"order": list(RUN_ORDER), "records": RECORDS,
              "operations": {w: OPERATIONS[w] for w in RUN_ORDER},
              "cache_mib": CACHE_MIB, "arena_gib": ARENA_GIB, "run_clients": 96, "tag": tag,
              "unit": f"axiom-ycsb-splinter-5g-af-sweep-5b-20260920-{tag}.service",
              "binary_sha256": BINARY_SHA, "library_sha256": LIBRARY_SHA,
              "initial_predecessor": str(predecessor), "initial_predecessor_unit": prior["unit"],
              "initial_predecessor_identity": {k: prior[k] for k in IDENTITY_FIELDS},
              "initial_predecessor_started_utc": prior["started_utc"],
              "initial_controller_unit": initial_plan["unit"],
              "initial_controller_pid": str(initial_state["controller_pid"]),
              "initial_predecessor_outcome": "completed",
              "baselines": baselines, "prepared_utc": utc()}
    validate_plan(config)
    verify_initial(config)
    new(destination / "campaign.json", json.dumps(config, indent=2) + "\n")
    hashes(destination, [p for b in baselines.values() for p in b.values()], "baselines.sha256")
    hashes(destination, [str(PRIOR_BF / "campaign-inputs.sha256"), str(PRIOR_BF / "campaign-status.json"),
                         str(PRIOR_BF / "sweep-results.sha256"), str(predecessor / "tracked-service.status"),
                         str(predecessor / "completed-results.sha256"), str(predecessor / "summary.json"),
                         str(predecessor / "input.sha256"), str(predecessor / "manifest.sha256")],
           "initial-predecessor-inputs.sha256")
    frozen = [p.relative_to(destination).as_posix() for p in sorted(destination.rglob("*")) if p.is_file()]
    hashes(destination, frozen, "campaign-inputs.sha256")
    print(json.dumps({"prepared": str(destination), "unit": config["unit"]}, indent=2))


def prepare_arm(config, letter, predecessor, prior):
    result = ROOT / "runs" / letter
    result.mkdir()  # No implicit overwrite, retry, or replacement launch.
    unit = f"axiom-ycsb-postload-splinter-5g-af-{letter.lower()}-5b-20260920-{config['tag']}.service"
    names = ("runner.sh", "validate.py", "validate_ycsb_5b.py", "progress.py", "sample_process_system_io.sh",
             "workload.properties")
    for name in names:
        shutil.copy2(ROOT / name, result / name)
    for name in ("ycsb", "libsplinterdb.so"):
        os.link(ROOT / name, result / name)
    identity = {"unit": unit, "workload": letter, "expected_binary_sha256": BINARY_SHA,
                "expected_library_sha256": LIBRARY_SHA, "predecessor": str(predecessor),
                "campaign_root": str(ROOT),
                "prior_unit": prior["unit"], "prior_service_pid": prior["service_pid"],
                "prior_service_ticks": prior["service_start_ticks"], "prior_ycsb_pid": prior["ycsb_pid"],
                "prior_ycsb_ticks": prior["ycsb_start_ticks"], "prior_wrapper_pid": prior["wrapper_pid"],
                "discard_bytes": str(ARENA_GIB * 2**30)}
    new(result / "run-identity.env", "".join(f"{k}={shlex.quote(v)}\n" for k, v in identity.items()))
    hashes(result, [str(predecessor / name) for name in (
        "tracked-service.status", "run-identity.env", "summary.json", "completed-results.sha256")],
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
            "baseline_end_to_end_phases_sec": bm.get("End-to-end phases(sec)",
                sum(bm[k] for k in ("Load runtime(sec)", "Run runtime(sec)", "Run cleanup(sec)"))),
            "splinter_load_records_s": sm["Load throughput(ops/sec)"],
            "baseline_load_records_s": bm["Load throughput(ops/sec)"],
            "load_throughput_ratio": sm["Load throughput(ops/sec)"] / bm["Load throughput(ops/sec)"],
            "splinter_load_run_clients": [sm["Load threads"], sm["Run threads"]],
            "baseline_load_run_clients": [bm["Load threads"], bm["Run threads"]],
            "cache_note": ("Splinter 5 GiB unified pool; baseline 6 GiB unified pool" if engine == "splinter_6g"
                           else "Splinter 5 GiB unified pool; baseline 64 KiB data cache plus separate metadata"),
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
            and qualification.get("run_clients") == 96 and qualification.get("cache_mib") == CACHE_MIB and
            set(qualification.get("arms", {})) == set(RUN_ORDER), "missing fresh correctness qualification")
    command("sha256sum", "-c", "fresh-results.sha256", cwd=ROOT / "qualification")
    predecessor = pathlib.Path(config["initial_predecessor"])
    command("sha256sum", "-c", "initial-predecessor-inputs.sha256", cwd=ROOT)
    prior, _ = verify_initial(config)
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
                predecessor, prior, _ = verify_arm_predecessor(config, letter)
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
            print(f"{utc()} COMPLETE: 5 GiB, 96-client A B C D E F", flush=True)
        except Exception as exc:
            publish("HALTED", completed=completed, error=str(exc), **active)
            raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--verify-predecessor", choices=tuple(RUN_ORDER))
    mode.add_argument("--prepare", type=pathlib.Path, help="Stage immutable inputs in a fresh root campaign directory")
    args = parser.parse_args()
    if args.prepare:
        prepare(args.prepare)
    elif args.verify_predecessor:
        plan = json.loads((ROOT / "campaign.json").read_text())
        validate_plan(plan)
        command("sha256sum", "-c", "campaign-inputs.sha256", cwd=ROOT)
        command("sha256sum", "-c", "initial-predecessor-inputs.sha256", cwd=ROOT)
        verify_arm_predecessor(plan, args.verify_predecessor)
        print("Exact successful predecessor is inactive, preserved and safe to replace.")
    else:
        main(args.check)
