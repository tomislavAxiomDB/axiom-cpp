#!/usr/bin/env python3
"""Read-only format-2 Axiom pool catalog inspector; never mount or open data files.

The backing descriptor is O_RDONLY. Only the superblock and two bounded catalog
banks are read. No pool Mount, ioctl, write, sync, repair, or probe is performed.
Output ranges are half-open physical byte offsets. "Live" means named in the
durable storage catalog, not necessarily reachable by the database's indexes.
Run only on a quiescent, externally identity-checked retained pool.
"""
import argparse
import json
import os
from pathlib import Path
import stat
import statistics
import struct
import sys

PAGE = 4096
UNIT = 1 << 20
MAGIC = 0x314C4F4F504D5841
FRAME_MAGIC = 0x31474F4C4D5841
MASK64 = (1 << 64) - 1


def require(condition, message):
    if not condition:
        raise ValueError(message)


def rounded(value, alignment=PAGE):
    return (value + alignment - 1) // alignment * alignment


def checksum(data):
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & MASK64
    return value


def geometry(capacity):
    bank = rounded(max(4 * UNIT, min(capacity // 128, 128 * UNIT)), UNIT)
    start = rounded(PAGE + 2 * bank, UNIT)
    return bank, start, (capacity - start) // UNIT


def decode(payload, unit_count, nodes, full):
    """Mirror Volume::Decode, retaining raw byte names and allocation validity."""
    position = 0

    def u64():
        nonlocal position
        require(position + 8 <= len(payload), "truncated catalog integer")
        value, = struct.unpack_from("<Q", payload, position)
        position += 8
        return value

    if full:
        nodes.clear()
    count = u64()
    require(count <= len(payload) // 48, "invalid catalog node count")
    for _ in range(count):
        ident, revision, size, directory, name_len, count_units = [u64() for _ in range(6)]
        require(0 < ident < MASK64 and directory <= 1 and name_len <= 4096,
                "invalid inode identity/type/name length")
        require(name_len <= len(payload) - position and count_units <= unit_count
                and count_units <= (len(payload) - position - name_len) // 8,
                "invalid inode extent/name bounds")
        name = payload[position:position + name_len]
        position += name_len
        allocations = []
        for _ in range(count_units):
            packed = u64()
            physical, prefix = packed & 0xFFFFFFFF, packed >> 32
            require(physical < unit_count and (prefix <= 256 or prefix == 0xFFFFFFFF),
                    "invalid allocation bounds/validity")
            bits = sum(u64() << (64 * word) for word in range(4)) if prefix == 0xFFFFFFFF else (1 << prefix) - 1
            allocations.append((physical, bits))
        require(not name or size <= len(allocations) * UNIT, "inode size exceeds allocation")
        nodes[ident] = dict(id=ident, revision=revision, size=size, directory=bool(directory),
                            name=name, allocations=allocations)
    require(position == len(payload), "trailing catalog payload bytes")


def load_catalog(read, backing_bytes, expected_capacity=None):
    header = read(0, PAGE)
    magic, version, capacity, bank, start, unit, digest = struct.unpack_from("<7Q", header)
    require(magic == MAGIC and version == 2, "not an Axiom format-2 pool")
    require(digest == checksum(header[:48]) and unit == UNIT, "invalid pool superblock checksum/unit")
    require(64 * UNIT <= capacity <= backing_bytes and capacity % UNIT == 0,
            "invalid pool capacity or backing size")
    require(expected_capacity is None or capacity == expected_capacity, "unexpected pool capacity")
    computed_bank, computed_start, unit_count = geometry(capacity)
    require((bank, start) == (computed_bank, computed_start) and 0 < unit_count <= 0xFFFFFFFF,
            "invalid pool geometry")

    def frame(bank_id, position):
        if position + PAGE > bank:
            return None
        offset = PAGE + bank_id * bank + position
        data = read(offset, PAGE)
        fields = struct.unpack_from("<7Q", data)
        magic, epoch, sequence, length, full, digest, header_digest = fields
        if magic != FRAME_MAGIC or header_digest != checksum(data[:48]) or full > 1:
            return None
        if not 8 <= length <= bank - position - PAGE or position + PAGE + rounded(length) > bank:
            return None
        payload = read(offset + PAGE, rounded(length))[:length]
        if checksum(payload) != digest:
            return None
        return dict(epoch=epoch, sequence=sequence, length=length, full=full, payload=payload)

    heads = [frame(i, 0) for i in range(2)]
    valid = [head is not None and head["full"] == 1 and head["sequence"] == 0 for head in heads]
    require(any(valid), "no complete pool catalog checkpoint")
    active = 1 if not valid[0] or (valid[1] and heads[1]["epoch"] > heads[0]["epoch"]) else 0
    head = heads[active]
    nodes = {}
    decode(head["payload"], unit_count, nodes, True)
    epoch, position, sequence = head["epoch"], PAGE + rounded(head["length"]), 1
    while True:
        entry = frame(active, position)
        if entry is None or entry["epoch"] != epoch or entry["sequence"] != sequence or entry["full"] != 0:
            break
        decode(entry["payload"], unit_count, nodes, False)
        position += PAGE + rounded(entry["length"])
        sequence += 1
    names, used = set(), set()
    live = []
    for node in nodes.values():
        if not node["name"]:
            continue
        require(node["name"] not in names, "duplicate pool filename")
        names.add(node["name"])
        for physical, _ in node["allocations"]:
            require(physical not in used, "overlapping live pool extents")
            used.add(physical)
        live.append(node)
    require(any(n["name"] == b"." and n["directory"] for n in live), "missing pool root")
    return dict(capacity_bytes=capacity, bank_bytes=bank, data_start_bytes=start,
                unit_bytes=unit, unit_count=unit_count, active_bank=active,
                epoch=epoch, applied_frames=sequence, next_frame_offset_in_bank=position,
                valid_bank_heads=valid), live, used


def ranges(intervals):
    result = []
    for begin, end in sorted(intervals):
        if result and begin <= result[-1][1]:
            result[-1][1] = max(result[-1][1], end)
        else:
            result.append([begin, end])
    return result


def kind(name):
    value = name.lower()
    if value.endswith((b".sst", b".dat")):
        return "data"
    if b"wal" in value or value.endswith(b".log"):
        return "wal"
    return "metadata_or_other"


def describe(info, nodes, used):
    start, count = info["data_start_bytes"], info["unit_count"]
    by_kind = {key: dict(files=0, logical_bytes=0, allocated_bytes=0, written_bytes=0,
                        allocated_ranges=[], written_ranges=[]) for key in ("data", "wal", "metadata_or_other")}
    files, candidates, fragment_counts, all_run_lengths = [], [], [], []
    for node in sorted(nodes, key=lambda n: n["name"]):
        if node["directory"]:
            continue
        category = kind(node["name"])
        bucket = by_kind[category]
        allocations = node["allocations"]
        written, ordered_runs = [], []
        for index, (physical, bits) in enumerate(allocations):
            base = start + physical * UNIT
            bucket["allocated_ranges"].append((base, base + UNIT))
            if ordered_runs and physical == allocations[index - 1][0] + 1:
                ordered_runs[-1][1] += UNIT
            else:
                ordered_runs.append([base, base + UNIT])
            # Only wholly in-EOF, known-written 4KiB pages are probe eligible.
            pages = min(256, max(0, (node["size"] - index * UNIT) // PAGE))
            page = 0
            while page < pages:
                if not (bits >> page) & 1:
                    page += 1
                    continue
                first = page
                while page < pages and (bits >> page) & 1:
                    page += 1
                written.append((base + first * PAGE, base + page * PAGE))
        written = ranges(written)
        name = node["name"].decode("utf-8", "backslashreplace")
        bucket["files"] += 1
        bucket["logical_bytes"] += node["size"]
        bucket["allocated_bytes"] += len(allocations) * UNIT
        bucket["written_bytes"] += sum(end - begin for begin, end in written)
        bucket["written_ranges"].extend(written)
        files.append(dict(name=name, category=category, inode=node["id"], logical_bytes=node["size"],
                          allocated_units=len(allocations), logical_order_physical_runs=ordered_runs,
                          written_physical_ranges=written))
        if category == "data":
            fragment_counts.append(len(ordered_runs))
            all_run_lengths.extend(end - begin for begin, end in ordered_runs)
            candidates.extend(dict(name=name, offset=begin, size=end - begin, end=end)
                              for begin, end in written)
    for bucket in by_kind.values():
        bucket["allocated_ranges"] = ranges(bucket["allocated_ranges"])
        bucket["written_ranges"] = ranges(bucket["written_ranges"])
    free = ranges((start + physical * UNIT, start + (physical + 1) * UNIT)
                  for physical in range(count) if physical not in used)
    return dict(geometry=info,
                scope="durable catalog namespace; not database key reachability or NAND placement",
                range_convention="[begin,end), bytes; written ranges contain full in-EOF 4KiB pages only",
                metadata_prefix_range=[0, start],
                allocated_bytes=len(used) * UNIT, free_bytes=(count - len(used)) * UNIT,
                allocated_fraction_of_data_area=len(used) / count,
                free_physical_ranges=free, categories=by_kind,
                data_fragmentation=dict(files=len(fragment_counts),
                    median_runs_per_file=statistics.median(fragment_counts) if fragment_counts else None,
                    median_logical_order_physical_run_bytes=statistics.median(all_run_lengths) if all_run_lengths else None),
                largest_fully_written_data_ranges=sorted(candidates, key=lambda x: (-x["size"], x["offset"]))[:20],
                files=files,
                caveats=["Free does not mean discarded or zero; the allocator recycles without discard/zeroing.",
                         "Written data files can include obsolete records/padding; catalog validity is not lookup reachability.",
                         "Filename categories are explicit suffix/name heuristics, not database manifest validation.",
                         "A whole-prefix read probe samples free/unwritten/metadata space too; it is not a live-data-only probe."])


def inspect(path, expected_capacity, expected_serial):
    path = os.path.abspath(path)
    before = os.lstat(path)
    require(not stat.S_ISLNK(before.st_mode), "symlink input refused; supply canonical backing path")
    block = stat.S_ISBLK(before.st_mode)
    require(block or stat.S_ISREG(before.st_mode), "backing must be a regular file or block device")
    serial = None
    if block:
        require(expected_serial is not None and expected_capacity is not None,
                "block inspection requires --expected-serial and --expected-capacity-bytes")
        device = Path(f"/sys/dev/block/{os.major(before.st_rdev)}:{os.minor(before.st_rdev)}")
        serial = (device / "device/serial").read_text().strip()
        require(serial == expected_serial, "block device serial mismatch")
        backing_bytes = int((device / "size").read_text()) * 512
    else:
        require(expected_serial is None, "serial guard applies only to block devices")
        backing_bytes = before.st_size
    # Deliberately no O_RDWR/O_CREAT/O_TRUNC, Mount, sync, or device ioctl.
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
    try:
        after = os.fstat(fd)
        require((before.st_dev, before.st_ino, before.st_rdev, before.st_mode) ==
                (after.st_dev, after.st_ino, after.st_rdev, after.st_mode), "backing identity changed on open")
        reads, byte_count = 0, 0

        def read(offset, size):
            nonlocal reads, byte_count
            require(0 <= offset <= backing_bytes and 0 <= size <= backing_bytes - offset,
                    "catalog read outside backing")
            data = bytearray()
            while len(data) < size:
                part = os.pread(fd, size - len(data), offset + len(data))
                require(part, "short catalog read")
                reads += 1
                byte_count += len(part)
                data.extend(part)
            return bytes(data)

        info, nodes, used = load_catalog(read, backing_bytes, expected_capacity)
        output = describe(info, nodes, used)
        output.update(path=path, backing_bytes=backing_bytes, serial=serial,
                      open_mode="O_RDONLY", catalog_read_calls=reads, catalog_read_bytes=byte_count)
        return output
    finally:
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path")
    parser.add_argument("--expected-capacity-bytes", type=int)
    parser.add_argument("--expected-serial")
    args = parser.parse_args()
    try:
        result = inspect(args.path, args.expected_capacity_bytes, args.expected_serial)
        json.dump(result, sys.stdout, indent=2)
        print()
    except (OSError, ValueError, struct.error) as error:
        print(f"storage inspection failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
