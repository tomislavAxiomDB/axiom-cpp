#!/usr/bin/env python3
"""Preserve every allocated raw-pool unit before temporary fresh-pool KV use.

Requires the caller to hold the benchmark lock and an idle, verified raw device.
Restore additionally requires the SHA256 of the exact catalog being replaced.
Unlike the namespace image helper, this includes foreign/root-node data.
"""
import argparse
import concurrent.futures
import hashlib
import importlib.util
import json
import mmap
import os
import pathlib
import stat
import subprocess
import time

HELPER = pathlib.Path("/mnt/nvme1/axiom-postload-image.20261015/pool_image.py")
spec = importlib.util.spec_from_file_location("namespace_image", HELPER)
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
SERIAL = "AWS648C7147E0B6DA632"


def catalog_digest(nodes):
    return hashlib.sha256(json.dumps(p.frozen(nodes), sort_keys=True,
                                    separators=(",", ":")).encode()).hexdigest()


def preflight():
    p.preflight()
    p.require(stat.S_ISBLK(os.stat(p.DEVICE).st_mode), "not a block device")
    p.require(not pathlib.Path(p.DEVICE).is_symlink(), "device is a symlink")
    serial = subprocess.check_output(["lsblk", "-dn", "-o", "SERIAL", p.DEVICE], text=True).strip()
    size = int(subprocess.check_output(["blockdev", "--getsize64", p.DEVICE], text=True))
    p.require(serial == SERIAL and size == p.PHYSICAL, "device identity differs")
    p.require(not list(pathlib.Path("/sys/class/block/nvme2n1/holders").iterdir()), "device has holders")
    users = subprocess.run(["fuser", p.DEVICE], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    p.require(users.returncode == 1, "device is open or open-user check failed")
    p.require(subprocess.check_output(["stat", "-c", "%U:%G %a", p.DEVICE], text=True).strip()
              == "root:disk 660", "device permissions differ")


def verify(image):
    index = json.loads((image / "index.json").read_text())
    p.require(index["kind"] == "whole-allocated-pool-v1", "not a complete-pool image")
    p.require(index["serial"] == SERIAL and index["capacity"] == p.CAPACITY
              and index["physical"] == p.PHYSICAL, "image device differs")
    units = index["units"]
    p.require(units == sorted(set(units)), "invalid unit list")
    p.require(len(index["unit_blake2b16"]) == len(units), "hash count differs")
    p.require((image / "units.bin").stat().st_size == len(units) * p.UNIT, "image size differs")
    p.require(all(0 <= u < index["geometry"]["unit_count"] and
                  index["prefix_bytes"] + (u + 1) * p.UNIT <= p.CAPACITY for u in units),
              "unit outside pool")
    catalog_units = sorted({a[0] for n in index["catalog"].values() for a in n[2]})
    p.require(catalog_units == units, "image omits allocated catalog units")
    prefix = (image / "prefix.bin").read_bytes()
    p.require(len(prefix) == index["prefix_bytes"] and
              hashlib.blake2b(prefix, digest_size=16).hexdigest() == index["prefix_blake2b16"],
              "image prefix corrupt")
    fd = os.open(image / "units.bin", os.O_RDONLY | os.O_DIRECT | os.O_CLOEXEC)
    try:
        def check(item):
            i, physical, count = item
            buf = mmap.mmap(-1, count * p.UNIT)
            try:
                p.pread_full(fd, buf, i * p.UNIT)
                p.require(p.digests(buf, count) == index["unit_blake2b16"][i:i + count],
                          f"image unit hash mismatch at {physical}")
            finally:
                buf.close()
        with concurrent.futures.ThreadPoolExecutor(p.THREADS) as ex:
            list(ex.map(check, p.chunks(units)))
    finally:
        os.close(fd)
    return index


def capture(image):
    preflight()
    began = time.time()
    info, nodes, used = p.catalog()
    units = sorted({u for n in nodes.values() for u, _ in n["allocations"]})
    start = info["data_start_bytes"]
    p.require(units, "empty source pool")
    free = os.statvfs(image.parent).f_bavail * os.statvfs(image.parent).f_frsize
    p.require(free > (len(units) * p.UNIT + start) * 1.1, "insufficient backup space")
    image.mkdir(exist_ok=False)
    device = os.open(p.DEVICE, os.O_RDONLY | os.O_DIRECT | os.O_CLOEXEC)
    target = os.open(image / "units.bin", os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_DIRECT, 0o644)
    try:
        hashes = p.copy_units(p.chunks(units), device, lambda i, u: start + u * p.UNIT,
                              target, lambda i, u: i * p.UNIT)
        os.fsync(target)
        prefix = mmap.mmap(-1, start)
        p.pread_full(device, prefix, 0)
        with (image / "prefix.bin").open("xb") as out:
            out.write(prefix)
            out.flush()
            os.fsync(out.fileno())
        prefix_hash = hashlib.blake2b(prefix, digest_size=16).hexdigest()
        prefix.close()
    finally:
        os.close(device)
        os.close(target)
    info_after, nodes_after, _ = p.catalog()
    p.require(info_after == info and p.frozen(nodes_after) == p.frozen(nodes), "pool changed during capture")
    index = dict(kind="whole-allocated-pool-v1", serial=SERIAL, physical=p.PHYSICAL,
                 capacity=p.CAPACITY, geometry=info, units=units, unit_blake2b16=hashes,
                 prefix_bytes=start, prefix_blake2b16=prefix_hash, catalog=p.frozen(nodes),
                 catalog_sha256=catalog_digest(nodes),
                 helper_sha256=hashlib.sha256(HELPER.read_bytes()).hexdigest(),
                 captured_utc=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))
    with (image / "index.json").open("x") as out:
        json.dump(index, out)
        out.write("\n")
        out.flush()
        os.fsync(out.fileno())
    verify(image)  # Read every image byte back before allowing fresh-pool reuse.
    receipt = dict(state="VERIFIED", units=len(units), bytes=len(units) * p.UNIT,
                   catalog_sha256=index["catalog_sha256"], seconds=time.time() - began,
                   index_sha256=hashlib.sha256((image / "index.json").read_bytes()).hexdigest())
    (image / "verified.json").write_text(json.dumps(receipt, indent=2) + "\n")
    return receipt


def restore(image, replace_catalog_sha256):
    preflight()
    began = time.time()
    index = verify(image)  # Verify the entire image before the first raw write.
    info, nodes, _ = p.catalog()
    p.require(catalog_digest(nodes) == replace_catalog_sha256, "current catalog differs from replacement receipt")
    start, units = index["prefix_bytes"], index["units"]
    p.require(info["data_start_bytes"] == start and
              info["unit_count"] == index["geometry"]["unit_count"], "pool geometry differs")
    source = os.open(image / "units.bin", os.O_RDONLY | os.O_DIRECT | os.O_CLOEXEC)
    target = os.open(p.DEVICE, os.O_WRONLY | os.O_DIRECT | os.O_CLOEXEC)
    try:
        p.copy_units(p.chunks(units), source, lambda i, u: i * p.UNIT,
                     target, lambda i, u: start + u * p.UNIT,
                     expect=index["unit_blake2b16"])
        os.fsync(target)
        prefix = mmap.mmap(-1, start)
        prefix[:] = (image / "prefix.bin").read_bytes()
        p.pwrite_full(target, prefix, 0)
        prefix.close()
        os.fsync(target)
    finally:
        os.close(source)
        os.close(target)
    _, restored, _ = p.catalog()
    p.require(p.frozen(restored) == index["catalog"], "restored catalog differs")
    # Verify every restored allocated unit, not just a sample.
    fd = os.open(p.DEVICE, os.O_RDONLY | os.O_DIRECT | os.O_CLOEXEC)
    try:
        def check(item):
            i, physical, count = item
            buf = mmap.mmap(-1, count * p.UNIT)
            try:
                p.pread_full(fd, buf, start + physical * p.UNIT)
                p.require(p.digests(buf, count) == index["unit_blake2b16"][i:i + count],
                          f"restored unit mismatch at {physical}")
            finally:
                buf.close()
        with concurrent.futures.ThreadPoolExecutor(p.THREADS) as ex:
            list(ex.map(check, p.chunks(units)))
    finally:
        os.close(fd)
    return dict(state="RESTORED", units=len(units), readback_units=len(units),
                seconds=time.time() - began, catalog_sha256=index["catalog_sha256"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("capture", "verify", "restore"))
    parser.add_argument("image", type=pathlib.Path)
    parser.add_argument("--replace-catalog-sha256")
    args = parser.parse_args()
    if args.action == "capture":
        result = capture(args.image)
    elif args.action == "verify":
        index = verify(args.image)
        result = {"state": "VERIFIED", "units": len(index["units"])}
    else:
        p.require(args.replace_catalog_sha256, "restore requires an exact replacement-catalog receipt")
        result = restore(args.image, args.replace_catalog_sha256)
    print(json.dumps(result), flush=True)
