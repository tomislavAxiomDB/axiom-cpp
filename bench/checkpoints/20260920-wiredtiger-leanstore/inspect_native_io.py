#!/usr/bin/env python3
"""Read-only Linux descriptor/alignment evidence, never database-content I/O.

Call only for the exact owned pilot/scored process after positive phase progress.
Snapshots do not prove every syscall over the process lifetime. Source tracing,
successful native I/O gates and byte-correctness tests remain separate evidence.
"""
import os
import pathlib
import re
import stat
import subprocess
import time


class SnapshotRace(RuntimeError):
    """A descriptor closed/reused during inspection; take a new bounded sample."""


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def fd_flags(text):
    found = re.findall(r"^flags:\s+([0-7]+)\s*$", text, re.MULTILINE)
    require(len(found) == 1, "missing/duplicate kernel descriptor flags")
    return int(found[0], 8)


def clean_path(path):
    return path.removesuffix(" (deleted)")


def within_database(engine, database, path):
    target, root = pathlib.PurePath(clean_path(path)), pathlib.PurePath(database)
    return target == root if engine == "leanstore" else target.is_relative_to(root)


def classify(engine, database, row):
    """Only explicitly bounded WT control files may be buffered."""
    require(engine in ("wiredtiger", "leanstore"), "unknown native engine")
    if not within_database(engine, database, row["path"]):
        return None
    if stat.S_ISDIR(row["mode"]):
        require(engine == "wiredtiger", "native data path unexpectedly a directory")
        return "directory"
    require(stat.S_ISREG(row["mode"]), "this verifier requires filesystem-backed native fixtures")
    if engine == "leanstore":
        access = row["flags"] & os.O_ACCMODE
        require(access in (os.O_RDONLY, os.O_WRONLY, os.O_RDWR), "invalid access mode")
        return {os.O_RDONLY: "recovery", os.O_WRONLY: "wal", os.O_RDWR: "data"}[access]
    name = pathlib.PurePath(clean_path(row["path"])).name
    if name.endswith(".wt"):
        return "data"
    if re.fullmatch(r"WiredTiger(?:Log|Preplog|Tmplog)\.[0-9]+", name):
        return "wal"
    controls = {"WiredTiger", "WiredTiger.lock", "WiredTiger.turtle", "WiredTiger.turtle.set",
                "WiredTiger.basecfg", "WiredTiger.basecfg.set", "WiredTiger.config"}
    require(name in controls and row["size_bytes"] <= 1024**2,
            "unclassified/oversized database file: " + name)
    return "small_control_file"


def parse_alignment(output):
    pairs = re.findall(r"^stat\.(mask|dio_mem_align|dio_offset_align) = (\S+)\s*$",
                       output, re.MULTILINE)
    values = dict(pairs)
    require(len(pairs) == 3 and set(values) == {"mask", "dio_mem_align", "dio_offset_align"},
            "missing/duplicate statx direct-I/O alignment fields")
    fields = {key: int(value, 0) for key, value in values.items()}
    require(fields["mask"] & 0x2000, "filesystem did not report STATX_DIOALIGN")
    for key in ("dio_mem_align", "dio_offset_align"):
        alignment = fields[key]
        require(alignment > 0 and not alignment & (alignment - 1) and 4096 % alignment == 0,
                "filesystem direct-I/O alignment incompatible with 4096-byte engine I/O")
    return fields


def validate_snapshot(engine, database, rows, maps, wal_enabled=True):
    require(type(wal_enabled) is bool and (wal_enabled or engine == "wiredtiger"),
            "invalid or unsupported explicit WAL policy")
    bulk, control = [], []
    for row in rows:
        role = classify(engine, database, row)
        if role is None:
            continue
        if role in ("directory", "small_control_file"):
            control.append(dict(row, role=role))
            continue
        require(row["flags"] & os.O_DIRECT, "buffered native " + role + " descriptor: " + row["path"])
        # Background WT log preallocation can expose a still-empty new file.
        # It must nevertheless be direct/aligned; require populated data and
        # WAL handles separately below, not a nonempty size for every preplog.
        require(row["size_bytes"] >= 0 and row["size_bytes"] % 4096 == 0,
                "unaligned native data or WAL file")
        alignment = row.get("alignment", {})
        # Revalidate serialized evidence; a printed engine setting is not proof.
        parse_alignment("\n".join("stat." + key + " = " + str(alignment.get(key, 0))
                                    for key in ("mask", "dio_mem_align", "dio_offset_align")))
        bulk.append(dict(row, role=role))
    required_roles = {"data", "wal"} if wal_enabled else {"data"}
    require(required_roles <= {row["role"] for row in bulk if row["size_bytes"] > 0},
            "missing actual native data/WAL descriptor evidence")
    if not wal_enabled:
        require(not any(row["role"] == "wal" for row in bulk),
                "unexpected WAL descriptor in explicitly WAL-disabled diagnostic")
    if engine == "wiredtiger":
        require(any(pathlib.PurePath(clean_path(row["path"])).name == "ycsbc.wt"
                    and row["size_bytes"] > 0 for row in bulk), "missing actual YCSB table descriptor")
    mappings = []
    for line in maps.splitlines():
        parts = line.split(maxsplit=5)
        if len(parts) == 6 and parts[5].startswith("/") and within_database(engine, database, parts[5]):
            mappings.append(line)
    require(not mappings, "file-backed database mapping bypasses the intended cache accounting")
    return {"io_validation": "PASS", "scope": "DESCRIPTOR_SNAPSHOT_ONLY", "engine": engine,
            "wal_enabled": wal_enabled,
            "database": database, "direct_io_constant": os.O_DIRECT, "bulk_descriptors": bulk,
            "control_descriptors": control, "database_mappings": mappings}


class PhaseProgress:
    """Incremental common-harness phase detection, including short final beats."""
    def __init__(self):
        self.phase = None
        self.pending = ""

    def feed(self, text):
        self.pending += text
        lines = self.pending.split("\n")
        self.pending = lines.pop()
        active = None
        for line in lines:
            if line.startswith("Load threads:"):
                self.phase = "load"
            elif line.startswith("Run threads:"):
                self.phase = "run"
            elif line.startswith(("Load runtime(sec):", "Run runtime(sec):")):
                active = None  # The just-finished phase can no longer be sampled.
            beat = re.search(r"\b[0-9]+ sec: ([0-9]+) operations;", line)
            if beat and int(beat[1]) > 0:
                active = self.phase
        return active


def snapshot(pid, start_ticks, binary, engine, database, wal_enabled=True):
    """Inspect proc metadata and statx only; never read any database payload."""
    proc = pathlib.Path("/proc", str(pid))
    expected_binary = pathlib.Path(binary).resolve()

    def identity():
        actual_ticks = (proc / "stat").read_text().rsplit(") ", 1)[1].split()[19]
        require(actual_ticks == str(start_ticks) and (proc / "exe").resolve() == expected_binary,
                "native inspection process identity changed")

    require(type(pid) is int and pid > 1, "explicit valid process required")
    identity()
    started = time.monotonic()
    rows = []
    races = []
    for entry in sorted((proc / "fd").iterdir(), key=lambda path: int(path.name)):
        try:
            path = os.readlink(entry)
            if not within_database(engine, database, path):
                continue
            info = entry.stat()
            flags = fd_flags((proc / "fdinfo" / entry.name).read_text())
            row = dict(fd=int(entry.name), path=path, flags=flags, flags_octal=oct(flags),
                       mode=info.st_mode, inode=info.st_ino, device=info.st_dev,
                       size_bytes=info.st_size, allocated_bytes=info.st_blocks * 512)
            role = classify(engine, database, row)
            if role not in ("directory", "small_control_file", None):
                # This opens the proc fd read-only for statx, not for data I/O.
                checked = subprocess.run(["/usr/sbin/xfs_io", "-r", "-c",
                    "statx -r -m +dioalign", str(entry)], capture_output=True, text=True,
                    timeout=5, check=False)
                if checked.returncode:
                    if not entry.exists():
                        raise FileNotFoundError(str(entry))
                    raise RuntimeError("native statx query failed: " + checked.stderr)
                row["alignment"] = parse_alignment(checked.stdout)
            # FD numbers are reusable. Do not attribute a mixed sample to a file.
            after = entry.stat()
            if ((after.st_dev, after.st_ino) != (info.st_dev, info.st_ino)
                    or os.readlink(entry) != path
                    or fd_flags((proc / "fdinfo" / entry.name).read_text()) != flags):
                races.append(int(entry.name))
                continue
            rows.append(row)
        except FileNotFoundError:
            races.append(int(entry.name))
    maps = (proc / "maps").read_text()
    identity()
    # A raced descriptor could otherwise conceal the only non-direct handle.
    if races:
        raise SnapshotRace("native descriptors changed during snapshot: " + repr(races))
    report = validate_snapshot(engine, database, rows, maps, wal_enabled=wal_enabled)
    report.update(pid=pid, start_ticks=str(start_ticks), binary=str(expected_binary),
                  captured_utc=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                  elapsed_seconds=time.monotonic() - started,
                  method="proc fdinfo/maps + read-only statx; no attach, signals or payload reads")
    return report
