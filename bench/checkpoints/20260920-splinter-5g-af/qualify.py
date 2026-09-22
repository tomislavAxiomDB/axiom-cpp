#!/usr/bin/env python3
"""Small correctness-only 5 GiB 96-client A--F checks; never touches raw NVMe."""
import fcntl
import json
import os
import pathlib
import shlex
import subprocess
import tempfile

from controller import ROOT, RUN_ORDER, command, hashes, new, require, utc
from validate import CACHE_MIB, check_log, profile


def main():
    directory = ROOT / "qualification"
    require(not (directory / "fresh-result.json").exists() and
            not (directory / "scratch-path.txt").exists(), "qualification already attempted")
    scratch = pathlib.Path(tempfile.mkdtemp(prefix="splinter-5g-af-qualification.", dir="/mnt/nvme1"))
    new(directory / "scratch-path.txt", str(scratch) + "\n")
    environment = {k: v for k, v in os.environ.items() if not
                   (k.startswith("AXIOM_") or k in (
                       "LD_PRELOAD", "LD_LIBRARY_PATH", "MALLOC_ARENA_MAX", "MALLOC_CONF"))}
    environment.update(LD_LIBRARY_PATH=str(ROOT), LC_ALL="C", TZ="UTC")
    libraries = subprocess.run(["ldd", str(ROOT / "ycsb")], env=environment,
                               capture_output=True, text=True, check=True).stdout
    require(f"libsplinterdb.so => {ROOT}/libsplinterdb.so " in libraries,
            "qualified library is not selected by loader")
    new(directory / "ldd.txt", libraries)
    mixes = {"A": (".5", ".5", "0", "0", "0"),
             "B": (".95", ".05", "0", "0", "0"),
             "C": ("1", "0", "0", "0", "0"),
             "D": (".95", "0", ".05", "0", "0"),
             "E": ("0", "0", ".05", ".95", "0"),
             "F": (".5", "0", "0", "0", ".5")}
    summaries = {}
    for letter in RUN_ORDER:
        clients, bg = profile(letter)
        database = scratch / (letter + ".db")
        require(not database.exists(), "scratch already exists")
        props = {"recordcount": 1_000_000, "operationcount": 100_000,
                 "loadthreadcount": 20, "runthreadcount": clients, "status.interval": 1,
                 "measurementtype": "hdrhistogram",
                 "requestdistribution": "latest" if letter == "D" else "zipfian",
                 "minscanlength": 1, "maxscanlength": 100, "scanlengthdistribution": "uniform",
                 "splinterdb.dbpath": database, "splinterdb.direct": "true", "splinterdb.use_log": "true",
                 "splinterdb.cache_mb": CACHE_MIB, "splinterdb.disk_gb": 1128,
                 "splinterdb.memtable_mb": 192, "splinterdb.checkpoint_mb": 4352,
                 "splinterdb.page_kb": 4, "splinterdb.extent_kb": 128, "splinterdb.fanout": 8,
                 "splinterdb.io_qd": 256, "splinterdb.filter_hash_bits": 26,
                 "splinterdb.load_normal_bg": 32, "splinterdb.run_normal_bg": bg,
                 "splinterdb.load_memtable_bg": 2, "splinterdb.run_memtable_bg": 2,
                 "splinterdb.scan_prefetch": "false", "splinterdb.open_existing": "false"}
        props.update(dict(zip(("readproportion", "updateproportion", "insertproportion",
                               "scanproportion", "readmodifywriteproportion"), mixes[letter])))
        argv = [str(ROOT / "ycsb"), "-db", "splinterdb", "-threads", str(clients),
                "-P", str(ROOT / "workload.properties")]
        for key, value in props.items():
            argv += ["-p", f"{key}={value}"]
        argv += ["-s", "-load", "-run"]
        new(directory / f"{letter}.command.txt", shlex.join(argv) + "\n")
        with (directory / f"{letter}.log").open("x") as stream:
            result = subprocess.run(argv, env=environment, stdout=stream,
                                    stderr=subprocess.STDOUT, timeout=180)
        require(result.returncode == 0, "qualification process failed " + letter)
        with (directory / f"{letter}.log").open() as stream:
            summary = check_log(stream, letter, 1_000_000, 100_000, str(database))
        summary["qualification_only"] = True
        new(directory / f"{letter}.summary.json", json.dumps(summary, indent=2) + "\n")
        summaries[letter] = {"validation": summary["validation"], "transactions": 100_000}
        print(f"{utc()} correctness-only {letter}: PASS, production pool/arena/thread settings", flush=True)
    new(directory / "fresh-result.json", json.dumps({"validation": "PASS", "qualification_only": True,
        "run_clients": 96, "cache_mib": CACHE_MIB,
        "records_per_arm": 1_000_000, "transactions_per_arm": 100_000,
        "arms": summaries, "scratch": str(scratch), "completed_utc": utc()}, indent=2) + "\n")
    names = [p.name for p in sorted(directory.iterdir()) if p.is_file()]
    hashes(directory, names, "fresh-results.sha256")


if __name__ == "__main__":
    with pathlib.Path("/mnt/nvme1/.axiom-benchmark.lock").open("a") as benchmark_lock:
        fcntl.flock(benchmark_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        require(subprocess.run(["pgrep", "-x",
                "ycsb|axiom-ycsb|rocks-ycsb|axiom-cpp|fio|db_bench|splinterdb_test"],
                stdout=subprocess.DEVNULL).returncode == 1, "competing benchmark; refuse qualification")
        main()
