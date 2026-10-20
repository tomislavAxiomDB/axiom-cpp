#!/usr/bin/env python3
"""Build the two retained benchmark configurations from the qualified snapshot."""
import datetime
import fcntl
import hashlib
import json
import os
import pathlib
import subprocess
import time

root = pathlib.Path(__file__).resolve().parent
source = root / "source-v12"
manifest = json.loads((root / "source-v12-manifest.json").read_text())
state = {"source": str(source), "stages": {}, "state": "PREPARING"}
env = dict(os.environ, TMPDIR="/mnt/nvme1")
for key in list(env):
    if key.startswith("AXIOM_") or key in ("LD_PRELOAD", "MALLOC_CONF", "MALLOC_ARENA_MAX"):
        del env[key]


def save():
    (root / "benchmark-build-v12.json").write_text(json.dumps(state, indent=2) + "\n")


def check_source():
    for name, digest in manifest["files"].items():
        assert hashlib.sha256((source / name).read_bytes()).hexdigest() == digest, name
    for name, target in manifest["symlinks"].items():
        assert os.readlink(source / name) == target, name


def run(name, argv, cwd=source, environment=env):
    item = {"argv": list(map(str, argv)),
            "started_utc": datetime.datetime.now(datetime.timezone.utc).isoformat()}
    state["current"] = name
    state["stages"][name] = item
    save()
    print(name, "BEGIN", flush=True)
    with (root / ("build-v12-" + name + ".log")).open("w") as log:
        process = subprocess.Popen(item["argv"], cwd=cwd, env=environment,
                                   stdout=log, stderr=subprocess.STDOUT)
        item["pid"] = process.pid
        save()
        item["returncode"] = process.wait()
    item["finished_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    save()
    print(name, item["returncode"], flush=True)
    assert item["returncode"] == 0, name


common = ["-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
          "-DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF", "-DAXIOM_USE_JEMALLOC=OFF",
          "-DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10",
          "-DFETCHCONTENT_FULLY_DISCONNECTED=ON", "-DFETCHCONTENT_UPDATES_DISCONNECTED=ON"]
deps = ["-DFETCHCONTENT_SOURCE_DIR_" + name + "=/home/ubuntu/axiom-cpp/build/_deps/" + path + "-src"
        for name, path in (("XXHASH", "xxhash"), ("ABSEIL", "abseil"),
                           ("ZSTD", "zstd"), ("NLOHMANN_JSON", "nlohmann_json"))]
while (root / "v12-benchmark-launch-hold.json").exists():
    state.update(state="HELD_FOR_USER_DISCUSSION", pid=os.getpid())
    save()
    time.sleep(2)

with open("/mnt/nvme1/.axiom-benchmark.lock", "a") as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    assert json.loads((root / "validation-v12.json").read_text())["state"] == "PASS"
    check_source()
    state.update(state="RUNNING", pid=os.getpid())
    save()
    try:
        ycsb = root / "ycsb-v12"
        run("ycsb-configure", ["cmake", "-S", source / "third_party/YCSB-cpp", "-B", ycsb,
            "-DBIND_AXIOM=ON", "-DAXIOM_ROOT=" + str(source), "-DBIND_ROCKSDB=OFF",
            "-DBIND_SPLINTERDB=OFF", "-DBIND_LEVELDB=OFF", "-DBIND_LMDB=OFF",
            "-DBIND_WIREDTIGER=OFF", *common, *deps])
        run("ycsb-build", ["cmake", "--build", ycsb, "-j32", "--target", "ycsb", "axiom-storage"])
        workload = root / "workload-v12"
        run("workload-configure", ["cmake", "-S", source / "bench/workloads", "-B", workload,
            "-DAXIOM_WORKLOADS_ROCKSDB=ON",
            "-DRocksDB_DIR=/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install/lib/cmake/rocksdb",
            *common, *deps])
        run("workload-build", ["cmake", "--build", workload, "-j32", "--target",
            "axiom-relational-mixed", "axiom-test-relational", "test-concurrent-read-phase",
            "axiom-test-scan-fold-accounting"])
        run("postload-drivers", ["python3", "-B",
            "/mnt/nvme1/axiom-postload-image.20261015/build_drivers.py",
            workload, root / "drivers-v12"])
        checks = root / "workload-checks-v12"
        checks.mkdir(exist_ok=False)
        old = pathlib.Path("/mnt/nvme1/axiom-foldfirst-gate.20261020/workload-checks/run_checks.py").read_text()
        start = old.index("P=pathlib.Path")
        end = old.index("\ndef run", start)
        old = old[:start] + (
            f"P=pathlib.Path({str(root)!r}); B=P/'workload-v12'; "
            f"W=pathlib.Path({str(source / 'bench/workloads')!r}); ST=P/'workload-checks-v12'"
        ) + old[end:]
        (checks / "run_checks.py").write_text(old)
        run("workload-checks", ["python3", "-B", checks / "run_checks.py"],
            cwd=checks, environment=dict(env, AXIOM_IO_SCHED_MODE="pressure"))
        run("uninstrumented-fold-accounting", [workload / "axiom-test-scan-fold-accounting"])
        check_source()
        binaries = [ycsb / "ycsb", ycsb / "axiom-build/axiom-storage",
                    workload / "axiom-relational-mixed",
                    root / "drivers-v12/axiom-relational-mixed-existing"]
        state["binaries"] = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in binaries}
        state["state"] = "PASS"
    except BaseException as error:
        state.update(state="FAILED", error=repr(error))
        raise
    finally:
        state["finished_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        save()
