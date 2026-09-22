#!/usr/bin/env python3
"""One explicitly frozen calibration pilot AFTER its own native build gates.

No raw devices, scored 5B runs, automatic budget selection, retries or deletion.
Run only inside its own detached systemd user service (KillMode=control-group).
"""
import argparse
import fcntl
import json
import math
import os
import pathlib
import re
import resource
import shlex
import shutil
import subprocess
import time

from build_wiredtiger import BENCH_LOCK, digest, require
from native_plan import arguments, make_plan
from native_ready import check_builds
from validate_native import check_log
from inspect_native_io import PhaseProgress, SnapshotRace, snapshot


def stamp():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def ticks(pid):
    return pathlib.Path("/proc", str(pid), "stat").read_text().rsplit(") ", 1)[1].split()[19]


def new(path, value):
    with path.open("x") as stream:
        stream.write(value)


def write_json(path, value):
    new(path, json.dumps(value, indent=2) + "\n")


def pilot_plan(spec):
    require(spec.get("kind") == "calibration", "this runner only executes calibration pilots")
    require(type(spec.get("records")) is int and 1_000_000 <= spec["records"] <= 200_000_000
            and type(spec.get("transactions")) is int and 100_000 <= spec["transactions"] <= 100_000_000,
            "pilot counts outside explicitly bounded scope")
    require(spec.get("target_total_hwm_gib") in (7.3, 10.2), "unknown whole-process memory target")
    require(type(spec.get("timeout_seconds")) is int and 60 <= spec["timeout_seconds"] <= 7200,
            "invalid bounded pilot deadline")
    require(isinstance(spec.get("unit"), str) and re.fullmatch(
        r"axiom-ycsb-native-calibration-[a-z0-9-]+\.service", spec["unit"]), "invalid pilot unit")
    require(spec.get("service_scope", "user") in ("user", "system"), "invalid service scope")
    database = pathlib.Path(spec["database"])
    scratch = database.parent
    require(database.name == "database" and scratch.parent == pathlib.Path("/mnt/nvme1")
            and scratch.name.startswith("axiom-native-pilot.") and len(scratch.name) > 20,
            "pilot must use its explicit private scratch, never a raw device or broad path")
    plan = make_plan(spec["engine"], spec["workload"], "calibration", spec["records"],
                     spec["transactions"], str(database), spec["memory"], spec.get("load_clients"),
                     spec.get("wal_enabled", True))
    fixture = spec.get("fixture_bytes")
    require(type(fixture) is int and fixture >= 0, "invalid fixture capacity")
    if plan["engine"] == "wiredtiger":
        require(fixture == 0, "WT uses a fresh directory, not a pre-sized file")
    else:
        require(fixture % 4096 == 0 and fixture <= 3750000000000
                and fixture > spec["memory"]["virtual_gib"] * 1024**3,
                "native file must leave space beyond the full virtual data reservation")
    hashes = spec.get("prerequisite_results", {})
    require(set(hashes) == {spec["engine"]}
            and all(isinstance(sha, str) and re.fullmatch(r"[a-f0-9]{64}", sha)
                    for sha in hashes.values()), "freeze the selected engine's completed build result before pilot")
    return plan


def check_service(unit, scope="user"):
    require(scope in ("user", "system"), "invalid service scope")
    output = subprocess.check_output(["systemctl"] + (["--user"] if scope == "user" else []) + ["show", unit,
        "-p", "MainPID", "-p", "KillMode"], text=True)
    values = dict(line.split("=", 1) for line in output.splitlines())
    require(values == {"MainPID": str(os.getpid()), "KillMode": "control-group"},
            "pilot must own its exact detached service and all child lifetimes")


def parse_resources(lines):
    values = {}
    for line in lines:
        for name in ("User time (seconds)", "System time (seconds)",
                     "Maximum resident set size (kbytes)", "Exit status",
                     "Minor (reclaiming a frame) page faults", "Major (requiring I/O) page faults"):
            if line.strip().startswith(name + ":"):
                require(name not in values, "duplicate process resource metric")
                values[name] = float(line.strip()[len(name) + 1:])
    require(len(values) == 6 and all(math.isfinite(v) and v >= 0 for v in values.values())
            and values.get("Exit status") == 0 and values.get("Maximum resident set size (kbytes)", 0) > 0,
            "missing/failed whole-process resource result")
    return values


def execute(root, spec, plan, builds, lock):
    # A user manager can silently clamp the requested unit limit to its own
    # inherited ceiling. Verify the actual process before creating any DB.
    new(root / "process-limits.txt", pathlib.Path("/proc/self/limits").read_text())
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    require(resource.getrlimit(resource.RLIMIT_NOFILE)[0] >= 1048576,
            "actual NOFILE below 1048576; use a correctly provisioned service")
    database = pathlib.Path(plan["database"])
    scratch = database.parent
    require(scratch.is_dir() and scratch.resolve() == scratch and scratch.stat().st_uid == os.getuid()
            and not any(scratch.iterdir()), "scratch must be the existing empty owned private directory")
    require(shutil.disk_usage(root).free >= 1024**3, "insufficient persistent result storage")
    # Conservative pilot space guard, not a 5B storage extrapolation. The
    # sparse native fixture's apparent size does not count as physical free space.
    require(shutil.disk_usage(scratch).free >= max(64 * 1024**3, plan["records"] * 1024),
            "insufficient pilot scratch headroom")
    mount = subprocess.check_output(["findmnt", "-n", "-o", "SOURCE", "--target", str(scratch)], text=True).strip()
    require(mount == "/dev/nvme1n1", "pilot scratch is not on the intended filesystem")
    require(subprocess.run(["pgrep", "-x", "ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|splinterdb_test"],
                           stdout=subprocess.DEVNULL).returncode == 1, "competing benchmark")
    packet = builds[plan["engine"]]
    build_root = pathlib.Path(packet["root"])
    binary = build_root / "ycsb"
    require(digest(binary) == packet["artifacts"]["ycsb"], "pilot binary changed")
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith("AXIOM_") and key not in
                   ("LD_PRELOAD", "LD_LIBRARY_PATH", "MALLOC_ARENA_MAX", "MALLOC_CONF")}
    private_libs = build_root / ("sdk/lib" if plan["engine"] == "wiredtiger"
                                 else "dependencies/usr/lib/x86_64-linux-gnu")
    environment.update(LD_LIBRARY_PATH=str(private_libs), LC_ALL="C", TZ="UTC")
    loaded = subprocess.check_output(["ldd", str(binary)], env=environment, text=True)
    require("not found" not in loaded, "unresolved native library")
    if plan["engine"] == "wiredtiger":
        require(f"libwiredtiger.so" in loaded and str(private_libs) + "/libwiredtiger.so" in loaded,
                "incorrect WT library selected")
    else:
        require(str(private_libs) + "/libtbb.so" in loaded,
                "incorrect private native dependencies selected")
    new(root / "ldd.txt", loaded)
    write_json(root / "accepted-builds.json", builds)
    write_json(root / "native-plan.json", plan)
    argv = arguments(plan, str(binary))
    new(root / "command.txt", shlex.join(argv) + "\n")
    new(root / "environment.txt", "\n".join(key + "=" + environment[key]
        for key in ("LD_LIBRARY_PATH", "LC_ALL", "TZ")) + "\n")
    if plan["engine"] == "leanstore":
        fd = os.open(database, os.O_CREAT | os.O_EXCL | os.O_RDWR | os.O_CLOEXEC, 0o600)
        try:
            os.ftruncate(fd, spec["fixture_bytes"])
        finally:
            os.close(fd)
    else:
        database.mkdir(mode=0o700)
    run_process(root, spec, plan, argv, environment, lock)


def status(root, **values):
    with (root / "tracked-service.status").open("a") as stream:
        for key, value in values.items():
            stream.write(f"{key}={value}\n")


def run_process(root, spec, plan, argv, environment, lock):
    monitors = []
    handles = []
    io_reports = {}
    try:
        run_log = (root / "run.log").open("x")
        handles.append(run_log)
        wrapper = subprocess.Popen(["/usr/bin/time", "-v", "-o", str(root / "time.log")] + argv,
            env=environment, stdout=run_log, stderr=subprocess.STDOUT, pass_fds=(lock.fileno(),))
        status(root, wrapper_pid=wrapper.pid, wrapper_start_ticks=ticks(wrapper.pid))
        child = None
        for _ in range(100):
            children = pathlib.Path("/proc", str(wrapper.pid), "task", str(wrapper.pid), "children")
            if children.exists():
                for value in children.read_text().split():
                    path = pathlib.Path("/proc", value, "exe")
                    if path.resolve() == pathlib.Path(argv[0]):
                        child = int(value)
                        break
            if child is not None or wrapper.poll() is not None:
                break
            time.sleep(.05)
        require(child is not None, "could not bind pilot YCSB identity")
        child_ticks = ticks(child)
        status(root, ycsb_pid=child, ycsb_start_ticks=child_ticks,
               cpu_io_begin_us=time.time_ns() // 1000)
        for filename, command in (
            ("cpu-io-sampler.log", ["bash", str(root / "sample_process_system_io.sh"),
              str(child), child_ticks, "nvme1n1", str(root / "cpu-io-samples.tsv"), "250"]),
            ("iostat.log", ["iostat", "-y", "-t", "-x", "-c", "-d", "-m", "nvme1n1", "1"]),
        ):
            stream = (root / filename).open("x")
            handles.append(stream)
            monitors.append(subprocess.Popen(command, env=environment, stdout=stream,
                                             stderr=subprocess.STDOUT))
        # Require real kernel descriptors in BOTH phases, not merely a printed
        # configuration string. The observer reads proc/statx metadata only.
        # Short runs without an observable positive-progress window cannot pass.
        deadline = time.monotonic() + spec["timeout_seconds"]
        phase_progress = PhaseProgress()
        races = {"load": 0, "run": 0}
        with (root / "run.log").open() as progress_log:
            while wrapper.poll() is None:
                phase = phase_progress.feed(progress_log.read())
                if phase is not None and phase not in io_reports:
                    try:
                        report = snapshot(child, child_ticks, argv[0], plan["engine"], plan["database"],
                                          wal_enabled=plan["wal_enabled"])
                    except SnapshotRace:
                        races[phase] += 1
                        require(races[phase] <= 3, "native descriptor snapshots repeatedly raced")
                    else:
                        report["phase"] = phase
                        write_json(root / ("native-io-" + phase + ".json"), report)
                        io_reports[phase] = report
                if time.monotonic() >= deadline:
                    raise subprocess.TimeoutExpired(argv, spec["timeout_seconds"])
                time.sleep(.2)
        code = wrapper.returncode
        status(root, cpu_io_end_us=time.time_ns() // 1000, native_exit=code)
        require(code == 0, "pilot engine failed; preserve logs, no automatic retry")
        require(not pathlib.Path("/proc", str(child)).exists(), "pilot child has not exited")
        require(set(io_reports) == {"load", "run"}, "missing actual load/run direct-I/O evidence")
    finally:
        # These are only this invocation's own small observer processes. On
        # engine timeout/error, the required systemd control group owns cleanup;
        # the native process inherits the benchmark lock until it really exits.
        for monitor in monitors:
            if monitor.poll() is None:
                monitor.terminate()
            monitor.wait(timeout=10)
        for stream in handles:
            stream.close()
    with (root / "run.log").open() as stream:
        summary = check_log(stream, plan)
    with (root / "time.log").open() as stream:
        resources = parse_resources(stream)
    subprocess.run(["sha256sum", "--check", "--quiet", "input.sha256"], cwd=root, check=True)
    accepted = json.loads((root / "accepted-builds.json").read_text())[plan["engine"]]
    require(digest(pathlib.Path(argv[0])) == accepted["artifacts"]["ycsb"],
            "native binary changed during pilot")
    telemetry = root / "cpu-io-samples.tsv"
    with telemetry.open() as stream:
        header, columns, first = next(stream), next(stream), next(stream)
    require(f"pid={child} start_ticks={child_ticks} device=nvme1n1 " in header
            and "proc_rss_pages" in columns and first.split("\t")[0] == "0",
            "missing/mismatched process telemetry")
    peak_gib = resources["Maximum resident set size (kbytes)"] / 1024**2
    summary.update(validation="PASS", scope=("CALIBRATION_PILOT_ONLY" if plan["wal_enabled"]
        else "NON_DURABLE_CALIBRATION_PILOT_ONLY"),
        target_total_hwm_gib=spec["target_total_hwm_gib"], measured_whole_process_hwm_gib=peak_gib,
        whole_process_resources=resources, accepted_full_scale_memory_tier=False,
        storage_extrapolation="REQUIRES_REVIEW", native_io=io_reports, finished_utc=stamp())
    if spec.get("qualification_profile") == "FRESH_DATABASE_ONLY_RECOVERY_FAILED":
        summary.update(scope="FRESH_DATABASE_ONLY_CALIBRATION_PILOT",
                       qualification_profile=spec["qualification_profile"], recovery_validation="FAILED")
    write_json(root / "summary.json", summary)
    status(root, state="EXITED", exit=0, validation="PASS", finished_utc=stamp())
    names = ("run.log", "time.log", "command.txt", "environment.txt", "ldd.txt",
             "accepted-builds.json", "native-plan.json", "summary.json", "tracked-service.status",
             "cpu-io-samples.tsv", "cpu-io-sampler.log", "iostat.log",
             "native-io-load.json", "native-io-run.json")
    new(root / "completed-results.sha256", "".join(digest(root / name) + "  " + name + "\n" for name in names))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=pathlib.Path)
    parser.add_argument("--inside", action="store_true")
    parser.add_argument("--execute", action="store_true")
    args = parser.parse_args()
    require(args.inside and args.execute and os.geteuid() != 0,
            "explicit non-root detached execution required")
    root = args.root.resolve()
    require(root.parent == pathlib.Path("/home/ubuntu")
            and root.name.startswith("axiom-native-calibration.")
            and pathlib.Path(__file__).resolve().parent == root, "use the frozen persistent pilot root")
    require(not (root / "tracked-service.status").exists() and not (root / "run.log").exists(),
            "pilot already attempted; no automatic retry")
    subprocess.run(["sha256sum", "--check", "--quiet", "input.sha256"], cwd=root, check=True)
    spec = json.loads((root / "pilot.json").read_text())
    plan = pilot_plan(spec)
    check_service(spec["unit"], spec.get("service_scope", "user"))
    with BENCH_LOCK.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        builds = check_builds(plan["engine"])
        require(all(builds[engine]["result_sha256"] == sha
                    for engine, sha in spec["prerequisite_results"].items()), "native build result changed")
        new(root / "tracked-service.status", "")
        status(root, state="RUNNING", kind="calibration", unit=spec["unit"],
               service_scope=spec.get("service_scope", "user"),
               result_dir=root, started_utc=stamp(), service_pid=os.getpid(),
               service_start_ticks=ticks(os.getpid()), engine=plan["engine"],
               workload_letter=plan["workload"], records=plan["records"],
               operations=plan["transactions"], threads=96, load_threads=plan["load_clients"],
               wal_enabled=plan["wal_enabled"], durability_profile=plan["durability_profile"],
               phases="load run")
        try:
            execute(root, spec, plan, builds, lock)
        except BaseException as error:
            status(root, state="FAILED", validation="FAIL", exit=1, error=repr(error), finished_utc=stamp())
            raise


if __name__ == "__main__":
    main()
