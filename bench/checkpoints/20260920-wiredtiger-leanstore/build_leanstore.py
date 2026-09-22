#!/usr/bin/env python3
"""Pinned private native LeanStore build and gates, not a full benchmark sweep."""
import argparse
import fcntl
import json
import os
import pathlib
import shutil
import tempfile
import time

from build_wiredtiger import (BENCH_LOCK, HARNESS_SHA, check_predecessor,
                             command, digest, require, write_json)

COMMIT = "2907c6c5a220e7599fd9cdf1dcad798ef3ed75c5"
ARCHIVE_SHA = "882999688863bc7102019764056f546393fe79ffc4f93c50186ed5408421124e"
PACKAGES = {
    "googletest_1.17.0-1build1_all.deb": "d95efb69343d82eb823f82511c453319b1ff968b9e50a9af8362bec520953504",
    "libgtest-dev_1.17.0-1build1_amd64v3.deb": "20e413ddc48510202ee394fdd5362c323cbb3ae07aa43953395f56c9ea621738",
    "libhwloc15_2.13.0-2_amd64v3.deb": "753227527fc7f45493a5a975b9adec9ae3451d89b7671074d021fcfb91b0aad0",
    "libtbb-dev_2022.3.0-2_amd64v3.deb": "a56e0def436cec3a32a7f357b0b7ba60cb725e7f8199952f0f09dc692362dfe8",
    "libtbb12_2022.3.0-2_amd64v3.deb": "b4a273ee459e5c4df2508ef7af8653bc209a72cbaeb2e037b28087164abc7224",
    "libtbbbind-2-5_2022.3.0-2_amd64v3.deb": "48b22e04eab88408ad360f1d8eb78d4f1507ab36b3dec7c2bdd02af876f436be",
    "libtbbmalloc2_2022.3.0-2_amd64v3.deb": "33f4f97c2766cf1201dad3405817fb448aeb6073b1262b9486f55af389b59894",
}
SOURCE_PACKAGES = {
    "fmt-11.0.2-0c9fce2f.tar.gz": "5ae17bfa4d67a417d9dacd1536aa1fe4c08175896b1336276cde3d264e0e97de",
    "spdlog-1.15.0-8e561337.tar.gz": "cb2ced9b60620d7aa10615116c0f48f86c2108720adca40d5c2cdce09695e0c6",
}


def check_source_dependencies(packet):
    for name, sha in SOURCE_PACKAGES.items():
        require(digest(packet / name) == sha, "source dependency hash mismatch: " + name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source-packet", "dependency-packet", "harness-archive", "adapter-dir", "test-dir", "result-dir"):
        parser.add_argument("--" + name, required=True, type=pathlib.Path)
    parser.add_argument("--execute", action="store_true")
    args = parser.parse_args()
    archive = args.source_packet / "leanstore-no-exmap-2907c6c5.tar.gz"
    require(digest(archive) == ARCHIVE_SHA, "native archive hash mismatch")
    require(digest(args.harness_archive) == HARNESS_SHA, "shared harness hash mismatch")
    for name, sha in PACKAGES.items():
        require(digest(args.dependency_packet / name) == sha, "dependency hash mismatch: " + name)
    check_source_dependencies(args.dependency_packet)
    require(args.execute, "explicit --execute required; no build started")
    predecessor = check_predecessor()
    require(args.result_dir.is_dir() and not any(args.result_dir.iterdir()), "result directory must exist and be empty")
    require(args.result_dir.resolve().parent == pathlib.Path("/home/ubuntu"), "result directory must be persistent")
    require(shutil.disk_usage(args.result_dir).free > 1024**3, "insufficient persistent storage")
    with BENCH_LOCK.open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        check_predecessor()
        build(args, archive, predecessor)


def build(args, archive, predecessor):
    root = args.result_dir.resolve()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix="axiom-lean-build.", dir="/mnt/nvme1"))
    require(shutil.disk_usage(scratch).free > 80 * 1024**3, "insufficient private fixture storage")
    write_json(root / "identity.json", {"pid": os.getpid(), "scratch": str(scratch), "engine_commit": COMMIT,
        "predecessor": predecessor, "started_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())})
    frozen = root / "inputs"
    frozen.mkdir()
    for source, destination in ((args.adapter_dir, frozen / "leanstore"), (args.test_dir, frozen / "tests")):
        shutil.copytree(source, destination, ignore=shutil.ignore_patterns("__pycache__"))
    inputs = {str(path.relative_to(root)): digest(path) for path in sorted(frozen.rglob("*")) if path.is_file()}
    write_json(root / "input-hashes.json", inputs)
    steps = {}
    steps["extract-engine"] = command(root, "extract-engine", ["tar", "-xzf", str(archive), "-C", str(scratch)])
    steps["extract-harness"] = command(root, "extract-harness", ["tar", "-xzf", str(args.harness_archive),
                                          "-C", str(scratch), "ycsb-source"])
    engine = scratch / ("leanstore-" + COMMIT)
    harness = scratch / "ycsb-source"
    shutil.copytree(frozen / "leanstore", harness / "leanstore")
    patch = frozen / "tests/lean-native/io_safety.patch"
    steps["check-safety-patch"] = command(root, "check-safety-patch", ["git", "apply", "--check", "--recount", str(patch)], cwd=engine)
    steps["apply-safety-patch"] = command(root, "apply-safety-patch", ["git", "apply", "--recount", str(patch)], cwd=engine)
    deps = root / "dependencies"
    deps.mkdir()
    for index, name in enumerate(PACKAGES):
        label = "extract-dependency-" + str(index)
        steps[label] = command(root, label, ["dpkg-deb", "--extract", str(args.dependency_packet / name), str(deps)])
    source_deps = scratch / "source-dependencies"
    source_deps.mkdir()
    check_source_dependencies(args.dependency_packet)
    for index, name in enumerate(SOURCE_PACKAGES):
        label = "extract-source-dependency-" + str(index)
        steps[label] = command(root, label, ["tar", "-xzf", str(args.dependency_packet / name),
                                           "-C", str(source_deps)])
    # This process-local search path only affects the private build/gates.
    # There is no package installation or global loader configuration change.
    private_libs = str(deps / "usr/lib/x86_64-linux-gnu")
    os.environ["LD_LIBRARY_PATH"] = private_libs + (":" + os.environ["LD_LIBRARY_PATH"]
                                                  if os.environ.get("LD_LIBRARY_PATH") else "")
    build_dir = scratch / "build"
    steps["configure"] = command(root, "configure", ["cmake", "-S", str(frozen / "tests/lean-native"),
        "-B", str(build_dir), "-DCMAKE_BUILD_TYPE=Release",
        "-DLEANSTORE_SOURCE_ROOT=" + str(engine), "-DYCSB_SOURCE_ROOT=" + str(harness),
        "-DLEAN_DEPS_ROOT=" + str(deps), "-DBIND_AXIOM=OFF", "-DBIND_ROCKSDB=OFF",
        "-DLEAN_SOURCE_DEPS_ROOT=" + str(source_deps),
        "-DBIND_SPLINTERDB=OFF", "-DBIND_WIREDTIGER=OFF"])
    steps["compile"] = command(root, "compile", ["cmake", "--build", str(build_dir),
        "--parallel", "8", "--target", "ycsb", "test_leanstore_io", "test_leanstore_runtime"])
    steps["io-gates"] = command(root, "io-gates", [str(build_dir / "test_leanstore_io"),
                                                str(scratch / "io-gate.bin")])
    runtime = build_dir / "test_leanstore_runtime"
    for label, records in (("smoke", 96000), ("larger-than-pool", 12000000)):
        fixture = scratch / (label + ".db")
        fd = os.open(fixture, os.O_CREAT | os.O_EXCL | os.O_RDWR, 0o600)
        try:
            os.ftruncate(fd, 32 * 1024**3)
        finally:
            os.close(fd)
        for mode in ("create", "recover"):
            name = label + "-" + mode
            steps[name] = command(root, name, ["/usr/bin/time", "-v", "-o", str(root / (name + ".time.log")),
                str(runtime), mode, str(fixture), str(records)], timeout=600)
    artifacts = {}
    for source, name in ((build_dir / "frozen-harness/ycsb", "ycsb"),
                         (build_dir / "test_leanstore_io", "test_leanstore_io"),
                         (runtime, "test_leanstore_runtime")):
        shutil.copy2(source, root / name)
        artifacts[name] = digest(root / name)
    for path in deps.rglob("*"):
        if path.is_file() and not path.is_symlink():
            artifacts[str(path.relative_to(root))] = digest(path)
    require(all(digest(root / name) == sha for name, sha in inputs.items()), "frozen inputs changed during build")
    write_json(root / "result.json", {"state": "COMPLETE", "scope": "LEANSTORE_BUILD_AND_BINDING_GATES_ONLY",
        "finished_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "steps": steps,
        "artifacts": artifacts, "engine_archive_sha256": ARCHIVE_SHA, "engine_commit": COMMIT,
        "safety_patch_sha256": digest(patch), "shared_harness_archive_sha256": HARNESS_SHA,
        "source_dependencies_sha256": SOURCE_PACKAGES,
        "scratch": str(scratch), "memory_calibration": "NOT_RUN", "full_5b_sweeps": "NOT_RUN"})


if __name__ == "__main__":
    main()
