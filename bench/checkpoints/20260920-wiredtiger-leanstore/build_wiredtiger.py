#!/usr/bin/env python3
"""Pinned private WT build and correctness gates; never alongside a measured run.

This does NOT launch a 5B benchmark or choose the two calibrated memory budgets.
Execution requires all successful arms to finish, or the exact authorized
F continuation after the recorded E failure. A failed E is never scored PASS.
"""
import argparse
import fcntl
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import time

WT_COMMIT = "05c56015a42154ac8145366678a4f8eb419b5933"
WT_ARCHIVE_SHA = "5f0c4b1d9eb7a79194cfef7b4356c935b0eba54713b50a08679e130b042a221a"
HARNESS_SHA = "81afa865e4197d51d8e00a5ecebb9e3b3a063509e50820bd87c6356b0fb0f9f9"
PYTHON_PACKAGE = "libpython3.14-dev_3.14.4-1ubuntu0.2_amd64v3.deb"
PYTHON_PACKAGE_SHA = "0bdc9602918270b0e6e5d17340048af75fa08c1416e12adf2f42e314d661eae8"
PREDECESSOR = pathlib.Path("/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM")
PREDECESSOR_UNIT = "axiom-ycsb-splinter-5g-af-sweep-5b-20260920-zrzhi2FM.service"
BENCH_LOCK = pathlib.Path("/mnt/nvme1/.axiom-benchmark.lock")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    with pathlib.Path(path).open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def python_dependency(packet):
    package = packet / PYTHON_PACKAGE
    require(digest(package) == PYTHON_PACKAGE_SHA, "Python build-header package hash mismatch")
    return package


SPINLOCK_TYPES = ("pthread", "pthread_adaptive")


def engine_configuration(engine_src, engine_build, sdk, dependencies, spinlock_type="pthread"):
    # WT 11.3.1 unconditionally discovers Python Development before reading
    # ENABLE_PYTHON. Supply matching private headers, without host installation
    # or a native-engine patch. Python bindings remain disabled.
    require(spinlock_type in SPINLOCK_TYPES, "unsupported WT spinlock type")
    return ["cmake", "-S", str(engine_src), "-B", str(engine_build),
            "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_INSTALL_PREFIX=" + str(sdk),
            "-DSPINLOCK_TYPE:STRING=" + spinlock_type,
            "-DCMAKE_INSTALL_LIBDIR=lib", "-DENABLE_SHARED=ON", "-DENABLE_STATIC=OFF",
            "-DENABLE_STRICT=OFF", "-DENABLE_PYTHON=OFF", "-DHAVE_UNITTEST=OFF",
            "-DENABLE_SNAPPY=OFF", "-DENABLE_LZ4=OFF", "-DENABLE_ZLIB=OFF",
            "-DENABLE_ZSTD=OFF", "-DENABLE_SODIUM=OFF",
            "-DPython3_INCLUDE_DIR=" + str(dependencies / "usr/include/python3.14")]


def validate_locking_configuration(cache, header, spinlock_type):
    """Check generated native configuration, not merely the requested CLI flag."""
    require(spinlock_type in SPINLOCK_TYPES, "unsupported WT spinlock type")
    adaptive = spinlock_type == "pthread_adaptive"
    required = {
        "CMAKE_BUILD_TYPE:STRING=Release", "HAVE_DIAGNOSTIC:STRING=OFF",
        "SPINLOCK_TYPE:STRING=" + spinlock_type,
        "SPINLOCK_PTHREAD_MUTEX:INTERNAL=" + ("OFF" if adaptive else "ON"),
        "SPINLOCK_PTHREAD_MUTEX_ADAPTIVE:INTERNAL=" + ("ON" if adaptive else "OFF"),
        "SPINLOCK_GCC:INTERNAL=OFF",
    }
    require(required <= set(cache.splitlines()), "generated WT locking/build configuration mismatch")
    symbol = "SPINLOCK_PTHREAD_MUTEX_ADAPTIVE" if adaptive else "SPINLOCK_PTHREAD_MUTEX"
    require("#define SPINLOCK_TYPE " + symbol in header.splitlines(),
            "generated WT locking header mismatch")


def quiet_predecessor(state, plan, unit, pid_present):
    """Pure acceptance gate, independently testable without engine execution."""
    require(plan.get("unit") == PREDECESSOR_UNIT and plan.get("order") == list("ABCDEF")
            and plan.get("cache_mib") == 5120 and plan.get("run_clients") == 96,
            "wrong predecessor plan")
    require(state.get("state") == "COMPLETE", "Splinter 5 GiB campaign is not complete")
    completed = state.get("completed", {})
    require(set(completed) == set("ABCDEF") and
            all(row.get("validation") == "PASS" for row in completed.values()),
            "missing/failed predecessor arm")
    require(unit == {"ActiveState": "inactive", "MainPID": "0"} and not pid_present,
            "predecessor process is not fully exited")


def check_predecessor():
    output = subprocess.check_output([
        "systemctl", "--user", "show", PREDECESSOR_UNIT,
        "-p", "ActiveState", "-p", "MainPID"], text=True)
    unit = dict(line.split("=", 1) for line in output.splitlines())
    state = json.loads((PREDECESSOR / "campaign-status.json").read_text())
    if state.get("state") == "HALTED":
        from splinter_after_failed_e import check_complete
        return check_complete(state)
    plan = json.loads((PREDECESSOR / "campaign.json").read_text())
    pid = str(state.get("controller_pid", ""))
    require(pid.isdigit() and int(pid) > 1, "missing predecessor PID")
    quiet_predecessor(state, plan, unit, pathlib.Path("/proc", pid).exists())
    subprocess.run(["sha256sum", "--check", "--quiet", "campaign-inputs.sha256",
                    "sweep-results.sha256"], cwd=PREDECESSOR, check=True)
    return state


def command(log_root, name, args, timeout=1800, cwd=None):
    with (log_root / (name + ".log")).open("x") as stream:
        start = time.monotonic()
        result = subprocess.run(args, cwd=cwd, stdout=stream, stderr=subprocess.STDOUT,
                                timeout=timeout, check=False)
    require(result.returncode == 0, f"{name} failed ({result.returncode}); preserve its log")
    return {"command": list(map(str, args)), "seconds": time.monotonic() - start,
            "exit": result.returncode}


def write_json(path, value):
    with path.open("x") as output:
        json.dump(value, output, indent=2)
        output.write("\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-packet", required=True, type=pathlib.Path)
    parser.add_argument("--dependency-packet", required=True, type=pathlib.Path)
    parser.add_argument("--harness-archive", required=True, type=pathlib.Path)
    parser.add_argument("--adapter-dir", required=True, type=pathlib.Path)
    parser.add_argument("--test-dir", required=True, type=pathlib.Path)
    parser.add_argument("--result-dir", required=True, type=pathlib.Path)
    parser.add_argument("--spinlock-type", choices=SPINLOCK_TYPES, default="pthread")
    parser.add_argument("--execute", action="store_true")
    args = parser.parse_args()
    archive = args.source_packet / "wiredtiger-11.3.1-05c56015.tar.gz"
    require(digest(archive) == WT_ARCHIVE_SHA, "WT archive hash mismatch")
    require(digest(args.harness_archive) == HARNESS_SHA, "shared harness hash mismatch")
    python_dependency(args.dependency_packet)
    require(args.execute, "explicit --execute required; no build was started")
    predecessor = check_predecessor()
    require(args.result_dir.is_dir() and not any(args.result_dir.iterdir()),
            "result directory must exist and be empty")
    require(args.result_dir.resolve().parent == pathlib.Path("/home/ubuntu"),
            "results must be on the persistent root filesystem")
    require(shutil.disk_usage(args.result_dir).free > 1024**3, "insufficient result storage")

    # Hold the same exclusion lock as all measured arms, for the ENTIRE build,
    # link and database qualification interval. Never stop an active owner.
    with BENCH_LOCK.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        check_predecessor()
        build(args, archive, predecessor)


def build(args, archive, predecessor):
    root = args.result_dir.resolve()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix="axiom-wt-build.", dir="/mnt/nvme1"))
    require(shutil.disk_usage(scratch).free > 10 * 1024**3, "insufficient build scratch")
    write_json(root / "identity.json", {"pid": os.getpid(), "scratch": str(scratch),
               "predecessor": predecessor, "engine_commit": WT_COMMIT,
               "spinlock_type": args.spinlock_type,
               "started_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())})
    # The engine and shared harness are immutable archive inputs. Adapter/test
    # copies and their hashes are frozen before the first compilation starts.
    frozen = root / "inputs"
    frozen.mkdir()
    input_hashes = {}
    for source, destination in [(args.adapter_dir, frozen / "wiredtiger"),
                                (args.test_dir, frozen / "tests")]:
        shutil.copytree(source, destination, ignore=shutil.ignore_patterns("__pycache__"))
        for path in sorted(destination.rglob("*")):
            if path.is_file():
                input_hashes[str(path.relative_to(root))] = digest(path)
    write_json(root / "input-hashes.json", input_hashes)
    steps = {}
    steps["extract-engine"] = command(root, "extract-engine", ["tar", "-xzf", str(archive), "-C", str(scratch)])
    steps["extract-harness"] = command(root, "extract-harness", ["tar", "-xzf", str(args.harness_archive),
                                           "-C", str(scratch), "ycsb-source"])
    engine_src = scratch / ("wiredtiger-" + WT_COMMIT)
    harness = scratch / "ycsb-source"
    for name in ("wiredtiger_db.cc", "wiredtiger_db.h"):
        shutil.copy2(frozen / "wiredtiger" / name, harness / "wiredtiger" / name)
    sdk = root / "sdk"
    sdk.mkdir()
    engine_build = scratch / "engine-build"
    dependencies = scratch / "python-build-dependency"
    dependencies.mkdir()
    steps["extract-python-headers"] = command(root, "extract-python-headers", [
        "dpkg-deb", "--extract", str(python_dependency(args.dependency_packet)), str(dependencies)])
    cmake = engine_configuration(engine_src, engine_build, sdk, dependencies, args.spinlock_type)
    steps["configure-engine"] = command(root, "configure-engine", cmake)
    cache_path, header_path = engine_build / "CMakeCache.txt", engine_build / "config/wiredtiger_config.h"
    validate_locking_configuration(cache_path.read_text(), header_path.read_text(), args.spinlock_type)
    shutil.copy2(cache_path, root / "engine-CMakeCache.txt")
    shutil.copy2(header_path, root / "engine-wiredtiger_config.h")
    steps["check-engine-locking"] = {"exit": 0, "spinlock_type": args.spinlock_type}
    steps["build-engine"] = command(root, "build-engine", ["cmake", "--build", str(engine_build),
                                             "--parallel", "8", "--target", "wiredtiger_shared", "wt"])
    steps["install-engine"] = command(root, "install-engine", ["cmake", "--install", str(engine_build)])
    harness_build = scratch / "harness-build"
    steps["configure-harness"] = command(root, "configure-harness", [
        "cmake", "-S", str(harness), "-B", str(harness_build),
        "-DBIND_WIREDTIGER=ON", "-DBIND_AXIOM=OFF", "-DBIND_ROCKSDB=OFF", "-DBIND_SPLINTERDB=OFF",
        "-DWIREDTIGER_INCLUDE_DIR=" + str(sdk / "include"),
        "-DWIREDTIGER_LIB=" + str(sdk / "lib/libwiredtiger.so"),
        "-DCMAKE_BUILD_RPATH=" + str(sdk / "lib")])
    steps["build-harness"] = command(root, "build-harness", [
        "cmake", "--build", str(harness_build), "--parallel", "8", "--target", "ycsb"])
    tests_build = scratch / "tests-build"
    steps["configure-tests"] = command(root, "configure-tests", [
        "cmake", "-S", str(frozen / "tests"), "-B", str(tests_build),
        "-DCMAKE_BUILD_TYPE=Release", "-DYCSB_SOURCE_ROOT=" + str(harness),
        "-DWIREDTIGER_ROOT=" + str(sdk)])
    steps["build-tests"] = command(root, "build-tests", [
        "cmake", "--build", str(tests_build), "--parallel", "8"])
    steps["call-count-test"] = command(root, "call-count-test", [str(tests_build / "test_wiredtiger_update")])
    runtime_scratch = scratch / "runtime-db"
    runtime_scratch.mkdir()
    steps["native-runtime-test"] = command(root, "native-runtime-test", [
        str(tests_build / "test_wiredtiger_runtime"), str(runtime_scratch)])
    for source, name in ((harness_build / "ycsb", "ycsb"),
                         (tests_build / "test_wiredtiger_update", "test_wiredtiger_update"),
                         (tests_build / "test_wiredtiger_runtime", "test_wiredtiger_runtime")):
        shutil.copy2(source, root / name)
    artifacts = {name: digest(root / name) for name in (
        "ycsb", "test_wiredtiger_update", "test_wiredtiger_runtime", "sdk/lib/libwiredtiger.so",
        "engine-CMakeCache.txt", "engine-wiredtiger_config.h")}
    require(all(digest(root / path) == sha for path, sha in input_hashes.items()),
            "frozen adapter/test inputs changed during build")
    write_json(root / "result.json", {"state": "COMPLETE", "scope": "WT_BUILD_AND_BINDING_GATES_ONLY",
        "spinlock_type": args.spinlock_type,
        "finished_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "steps": steps, "artifacts": artifacts, "engine_archive_sha256": WT_ARCHIVE_SHA,
        "shared_harness_archive_sha256": HARNESS_SHA,
        "python_build_header_package": PYTHON_PACKAGE,
        "python_build_header_sha256": PYTHON_PACKAGE_SHA,
        "python_build_header_packet": str(args.dependency_packet),
        "scratch": str(scratch), "memory_calibration": "NOT_RUN", "full_5b_sweeps": "NOT_RUN"})


if __name__ == "__main__":
    main()
