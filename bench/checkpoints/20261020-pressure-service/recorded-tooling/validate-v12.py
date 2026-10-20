#!/usr/bin/env python3
"""Validation of the frozen pressure-service candidate; no performance run."""
import datetime
import fcntl
import hashlib
import json
import os
import pathlib
import subprocess
import sys

root = pathlib.Path(__file__).resolve().parent
source = root / "source-v12"
manifest = json.loads((root / "source-v12-manifest.json").read_text())
environment = dict(os.environ, TMPDIR="/mnt/nvme1")
for key in list(environment):
    if key.startswith("AXIOM_") or key in ("LD_PRELOAD", "MALLOC_CONF", "MALLOC_ARENA_MAX"):
        del environment[key]
state = {"source": str(source), "stages": {}}


def save():
    (root / "validation-v12.json").write_text(json.dumps(state, indent=2) + "\n")


def run(name, argv, env=None, cwd=source, required=True):
    item = {"argv": [str(a) for a in argv], "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    state["current"] = name
    state["stages"][name] = item
    save()
    print(name, "BEGIN", flush=True)
    with (root / ("v12-" + name + ".log")).open("w") as log:
        process = subprocess.Popen(item["argv"], cwd=cwd, env=env or environment,
                                   stdout=log, stderr=subprocess.STDOUT)
        item["pid"] = process.pid
        save()
        item["returncode"] = process.wait()
    item["finished_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
    print(name, item["returncode"], flush=True)
    if required and item["returncode"]:
        raise RuntimeError(name + " failed; see its log")
    return item["returncode"]


deps = [
    "-DFETCHCONTENT_SOURCE_DIR_" + name + "=/home/ubuntu/axiom-cpp/build/_deps/" + path + "-src"
    for name, path in (("XXHASH", "xxhash"), ("ABSEIL", "abseil"),
                       ("ZSTD", "zstd"), ("NLOHMANN_JSON", "nlohmann_json"))
]
common = ["-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF",
          "-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10", "-DAXIOM_USE_JEMALLOC=OFF"]
with open("/mnt/nvme1/.axiom-benchmark.lock", "a") as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    for name, digest in manifest["files"].items():
        assert hashlib.sha256((source / name).read_bytes()).hexdigest() == digest, name
    for name, target in manifest["symlinks"].items():
        assert os.readlink(source / name) == target, name
    state["pid"] = os.getpid()
    state["state"] = "RUNNING"
    save()
    try:
        test = source / "tests/test_io_scheduler_outstanding.cpp"
        for name, flags in (
            ("focused-macro-off", ["-O2", "-DAXIOM_INSTRUMENT=0"]),
            ("focused-sanitizer", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]),
        ):
            binary = root / "focused" / ("v12-" + name)
            run(name + "-build", ["g++", "-std=c++17", "-pthread", "-Wall", "-Wextra",
                                  "-I" + str(source / "include"), *flags, test, "-o", binary])
            run(name, ["timeout", "30s", binary],
                env=dict(environment, ASAN_OPTIONS="detect_leaks=1:halt_on_error=1",
                         UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"))
        release = root / "release-v12"
        run("release-configure", ["cmake", "-S", source, "-B", release,
                                 "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=ON", *common, *deps])
        run("release-build", ["cmake", "--build", release, "-j32"])
        # Exclude only upstream zstd test executables, not Axiom failures.
        run("release-tests", ["ctest", "--test-dir", release, "--output-on-failure", "-j16",
                              "--timeout", "1800", "-E", "^(fuzzer|zstreamtest)$"], required=False)
        run("pressure-integration", ["ctest", "--test-dir", release, "--output-on-failure", "-j8",
             "-R", "^(storage_pool|database_pool|pool_database_namespaces|io_scheduler.*|database_scan.*|database_seal_scan_coverage|transactions|transaction_multiget|database_snapshots|database_governor_shutdown|compaction_read_pipeline|streaming_route_journal|wal_write_pipeline|database_io_close.*|compaction_admission|grouped_scan.*|scan_fold.*|upper_cohort_fusion|exact_cohort_carry|preterminal_fold|young_run_fold|rolling_resident_fold)$"],
            env=dict(environment, AXIOM_IO_SCHED_MODE="pressure"), required=False)
        sanitizer = root / "sanitizer-v12"
        run("sanitizer-configure", ["cmake", "-S", source, "-B", sanitizer,
            "-DCMAKE_BUILD_TYPE=Debug", "-DBUILD_TESTING=ON", *common, *deps,
            "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer",
            "-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer",
            "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined"])
        run("sanitizer-build", ["cmake", "--build", sanitizer, "-j32"])
        run("sanitizer-tests", ["ctest", "--test-dir", sanitizer, "--output-on-failure", "-j12",
            "--timeout", "3600", "-R",
            "storage_pool|database_pool|pool_database_namespaces|memtable|scan|order|transactions|transaction_multiget|database_snapshots|database_get|batched_memory|column_families|database_merge|database_io_close|database_governor_shutdown|flush|trl|point_read|multiget|io_scheduler|compaction_read_pipeline|streaming_route_journal|wal_write_pipeline|compaction|fold|fusion|carry|rolling"],
            env=dict(environment, AXIOM_IO_SCHED_MODE="pressure",
                     ASAN_OPTIONS="detect_leaks=1:halt_on_error=1",
                     UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"), required=False)
        for name, digest in manifest["files"].items():
            assert hashlib.sha256((source / name).read_bytes()).hexdigest() == digest, name
        state["state"] = "PASS" if all(x["returncode"] == 0 for x in state["stages"].values()) else "FAILED"
    except BaseException as error:
        state["state"] = "FAILED"
        state["error"] = repr(error)
        raise
    finally:
        state["finished_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        save()
sys.exit(0 if state["state"] == "PASS" else 1)
