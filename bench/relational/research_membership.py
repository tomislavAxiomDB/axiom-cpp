#!/usr/bin/env python3
"""Safety/space experiment, NOT an engine feature or performance benchmark.

An exact, bounded integer tuple domain is represented by bounds. A Bloom filter
stores holes discovered by enumerating that domain against a sorted snapshot.
The retained certificate stores bounds and bits, never an array of full keys.
The oracle sets below belong to the test, not the certificate.

This deliberately does not claim concurrent publication, WAL recovery or an
approved production memory budget. Those are separate integration obligations.
"""
import hashlib
import json
import math
import random
import struct


class Certificate:
    def __init__(self, bounds, source, count, snapshot, byte_limit, error):
        self.bounds = tuple(bounds)
        self.snapshot = snapshot
        self.enabled = True
        self.volume = math.prod(hi - lo + 1 for lo, hi in bounds)
        holes = self.volume - count
        if holes < 0:
            raise ValueError("too many rows")
        bit_count = math.ceil(-holes * math.log(error) / math.log(2)**2) if holes else 0
        if (bit_count + 7) // 8 > byte_limit:
            raise ValueError("certificate exceeds the fixture's explicit byte limit")
        self.bits = bytearray((bit_count + 7) // 8)
        self.probes = max(1, round(len(self.bits) * 8 / holes * math.log(2))) if holes else 0
        expected = seen = 0
        for rank in source():
            if not expected <= rank < self.volume:
                raise ValueError("unordered, repeated or out-of-domain source row")
            for missing in range(expected, rank):
                self._add(missing)
            expected = rank + 1
            seen += 1
        if seen != count:
            raise ValueError("source count changed")
        for missing in range(expected, self.volume):
            self._add(missing)

    def rank(self, key):
        if len(key) != len(self.bounds):
            return None
        rank = 0
        for value, (lo, hi) in zip(key, self.bounds):
            if type(value) is not int or not lo <= value <= hi:
                return None
            rank = rank * (hi - lo + 1) + value - lo
        return rank

    def _positions(self, rank):
        # Hash choice is incidental to safety: even all collisions are safe.
        digest = hashlib.blake2b(str(rank).encode(), digest_size=16).digest()
        first = int.from_bytes(digest[:8], "little")
        step = int.from_bytes(digest[8:], "little") | 1
        for n in range(self.probes):
            yield (first + n * step) % (len(self.bits) * 8)

    def _add(self, rank):
        if not self.bits:
            # Dense certificate needs no filter. First invalidation disables
            # it rather than inventing an unapproved capacity reservation.
            self.enabled = False
            return
        for position in self._positions(rank):
            self.bits[position // 8] |= 1 << (position % 8)

    def invalidate_before_delete(self, key):
        rank = self.rank(key)
        if rank is not None:
            self._add(rank)

    def definite_yes(self, key, snapshot):
        rank = self.rank(key)
        if not self.enabled or snapshot < self.snapshot or rank is None:
            return False  # unknown, never a definitive rejection
        return not self.bits or any(
            not self.bits[p // 8] & (1 << (p % 8)) for p in self._positions(rank))

    def packed(self):
        # Prototype packed representation, not Python object/RSS accounting.
        header = struct.pack("<5Q", len(self.bounds), self.snapshot, self.volume,
                             self.probes, int(self.enabled))
        return header + b"".join(struct.pack("<2Q", *bound) for bound in self.bounds) + bytes(self.bits)


def check_all(cert, present, keys, snapshot):
    accepted = 0
    for key in keys:
        yes = cert.definite_yes(key, snapshot)
        if yes and cert.rank(key) not in present:
            raise AssertionError("false positive")
        accepted += yes
    return accepted


def main():
    randomizer = random.Random(20261028)
    volume = 1 << 16  # correctness fixture only; no representative settings
    rows = []
    for missing_fraction in (0, .001, .01, .1, .5):
        missing = set(randomizer.sample(range(volume), round(volume * missing_fraction)))
        present = set(range(volume)) - missing
        source = lambda: (rank for rank in range(volume) if rank in present)
        cert = Certificate(((1, volume),), source, len(present), 100, 65536, .01)
        key = lambda n: (n + 1,)
        accepted = check_all(cert, present, (key(n) for n in range(volume)), 100)
        assert not cert.definite_yes((0,), 100)
        assert not cert.definite_yes((volume + 1,), 100)
        assert not cert.definite_yes(("1",), 100)
        assert not cert.definite_yes((1, 2), 100)
        assert not cert.definite_yes((1,), 99)
        report = {"rows": len(present), "missing": len(missing),
                  "filter_bytes": len(cert.bits), "packed_certificate_bytes": len(cert.packed()),
                  "bits_per_present_key": 8 * len(cert.packed()) / len(present),
                  "definite_yes_fraction_of_present": accepted / len(present)}
        deleted = randomizer.sample(sorted(present), min(1000, len(present)))
        for n in deleted:
            cert.invalidate_before_delete(key(n))
            present.remove(n)
        check_all(cert, present, (key(n) for n in range(volume)), 101)
        # Aborted deletes and reinsertion may cause unknown answers, never an
        # erroneous positive. Bit clearing is intentionally absent.
        for n in deleted[:100]:
            present.add(n)
        check_all(cert, present, (key(n) for n in range(volume)), 102)
        if cert.bits:
            cert.bits[:] = b"\xff" * len(cert.bits)
            assert check_all(cert, present, (key(n) for n in range(volume)), 103) == 0
        rows.append(report)
    bounds = ((1, 8), (1, 10), (1, 100))
    missing = {0, 3, 999, 7999}
    present = set(range(8000)) - missing
    cert = Certificate(bounds, lambda: iter(sorted(present)), len(present), 1, 65536, .01)
    keys = ((a, b, c) for a in range(1, 9) for b in range(1, 11) for c in range(1, 101))
    check_all(cert, present, keys, 1)
    assert not cert.definite_yes((1, 1, 0), 1)
    assert not cert.definite_yes((1, 11, 1), 1)
    for source, count in ((lambda: iter([0, 0]), 2), (lambda: iter([0, 2]), 1),
                          (lambda: iter([0, 65536]), 2)):
        try:
            Certificate(((1, volume),), source, count, 1, 1 << 20, .01)
        except ValueError as error:
            assert "source" in str(error)
        else:
            raise AssertionError("invalid snapshot source accepted")
    print(json.dumps({"status": "PASS", "kind": "exhaustive bounded safety and packed-space fixture",
                      "false_positives": 0, "cases": rows,
                      "limits": ["No native engine integration or throughput measurement.",
                                 "Packed bytes exclude Python/oracle/construction memory.",
                                 "Requires exact domain admission; arbitrary strings use fallback.",
                                 "Concurrent publication, pending writes and durability remain unqualified."]}, indent=2))


if __name__ == "__main__":
    main()
