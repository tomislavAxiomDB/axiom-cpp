#!/usr/bin/env python3
"""One bounded, read-only cache-metadata snapshot of the exact frozen build.

No ptrace attach, signals, inferior calls, writes, or database-page reads.
Offsets come from this library's DWARF, with binary hashes and PID start time
checked before/after. Slot counts are a rolling snapshot, not globally atomic.
"""
import argparse
import collections
import datetime
import hashlib
import os
import pathlib
import struct
import time

BINARY_SHA = "382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f"
LIBRARY_SHA = "f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe"
PAGE_TYPES = ("INVALID", "TRUNK", "BRANCH", "MEMTABLE", "FILTER", "LOG", "BLOB", "SUPERBLOCK", "MISC")


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def fields(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)


def snapshot(root, pid, ticks):
    status = fields(root / "tracked-service.status")
    require(status.get("state") == "RUNNING" and status.get("ycsb_pid") == str(pid)
            and status.get("ycsb_start_ticks") == str(ticks), "tracked identity mismatch")
    proc = pathlib.Path("/proc", str(pid))

    def identity():
        actual = proc.joinpath("stat").read_text().rsplit(") ", 1)[1].split()[19]
        require(actual == str(ticks) and proc.joinpath("exe").resolve() == root / "ycsb",
                "live process identity mismatch")

    identity()
    for name, expected in (("ycsb", BINARY_SHA), ("libsplinterdb.so", LIBRARY_SHA)):
        with (root / name).open("rb") as source:
            require(hashlib.file_digest(source, "sha256").hexdigest() == expected,
                    "unqualified binary/layout")
    maps = [line.split(maxsplit=5) for line in proc.joinpath("maps").read_text().splitlines()]
    bases = [int(row[0].split("-")[0], 16) for row in maps if len(row) == 6
             and row[5] == str(root / "ycsb") and int(row[2], 16) == 0]
    require(len(bases) == 1, "ambiguous executable base")
    require(any(len(row) == 6 and row[5] == str(root / "libsplinterdb.so") for row in maps),
            "wrong loaded library")
    start_utc = datetime.datetime.now(datetime.timezone.utc).isoformat()
    started = time.monotonic()
    fd = os.open(proc / "mem", os.O_RDONLY | os.O_CLOEXEC)
    try:
        def read(address, size):
            data = os.pread(fd, size, address)
            require(len(data) == size, "short metadata read")
            return data

        u64 = lambda address: struct.unpack("<Q", read(address, 8))[0]
        u32 = lambda address: struct.unpack("<I", read(address, 4))[0]
        global_db = bases[0] + 0x3DB48  # ycsbc::SplinterDB::db_, exact ELF symbol
        db = u64(global_db)
        require(db != 0, "database is not open")
        cache = db + 29248
        config, entries = u64(cache + 8), u64(cache + 72)
        capacity, pages = u64(config + 16), u32(config + 304)
        require(capacity == int(status["cache_bytes"]) and capacity in (5 * 1024**3, 6 * 1024**3)
                and pages * 4096 == capacity, "live cache geometry mismatch")
        size = pages * 64
        require(any("r" in row[1] and int(row[0].split("-")[0], 16) <= entries
                    and entries + size <= int(row[0].split("-")[1], 16) for row in maps),
                "entry array is not contained in a readable mapping")
        counts, types = collections.Counter(), collections.Counter()
        for offset in range(0, size, 4 * 1024**2):
            data = read(entries + offset, min(4 * 1024**2, size - offset))
            for flags, kind in struct.iter_unpack("<16xI12xI28x", data):
                require(flags & ~127 == 0 and kind < len(PAGE_TYPES), "unexpected entry layout")
                if flags & 1:  # CC_FREE
                    counts["free"] += 1
                else:
                    counts["occupied"] += 1
                    types[PAGE_TYPES[kind]] += 1
                    counts["loading"] += bool(flags & 16)
                    counts["clean"] += bool(flags & 4)
        require(u64(global_db) == db and u64(cache + 72) == entries, "cache changed during snapshot")
        identity()
        return {"pid": pid, "start_ticks": ticks, "started_utc": start_utc,
                "seconds": time.monotonic() - started, "metadata_bytes_read": size,
                "cache_bytes": capacity, "page_capacity": pages,
                "occupied_fraction": counts["occupied"] / pages,
                "slot_counts": dict(counts), "occupied_page_types": dict(types),
                "snapshot": "rolling_non_atomic", "process_stopped": False}
    finally:
        os.close(fd)


if __name__ == "__main__":
    import json
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=pathlib.Path)
    parser.add_argument("pid", type=int)
    parser.add_argument("start_ticks", type=int)
    args = parser.parse_args()
    print(json.dumps(snapshot(args.run.resolve(), args.pid, args.start_ticks), indent=2))
