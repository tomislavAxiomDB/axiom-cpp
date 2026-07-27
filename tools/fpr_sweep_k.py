#!/usr/bin/env python3
"""Sweep K (fingerprint bits) x N (elements) using the EXISTING collision test's
hash, and report both rates the TRLMap cares about.

Reuses /root/hash_collision_test.py's hash_to_nbit + generate_random_key so the
numbers are directly comparable to that tool; the only change is that the key set
is generated ONCE and re-hashed per K (key generation dominated its runtime).

Two different rates, and conflating them is easy:

  member collision rate  -- what hash_collision_test.py prints. Of N inserted
      keys, the fraction landing on a fingerprint already present. This is the
      rate at which a lookup for a REAL key gets an EXTRA candidate alongside it.
      ~ N/(2*2^K) for N << 2^K.

  false candidates/query -- for a key NOT in the map, the expected number of
      stored fingerprints it matches: N/2^K exactly. This is the FPR the read
      path pays as wasted probes, and it is ~2x the member collision rate.

For the TRLMap, K = bsp + la: the slot index contributes bsp bits and the
lookahead field the rest, so only the total matters here.
"""
import sys, argparse, math
sys.path.insert(0, "/root")
from hash_collision_test import hash_to_nbit, generate_random_key
import random


def sweep(n, k_list, seed=1234, probes=0):
    random.seed(seed)
    keys, seen = [], set()
    while len(keys) < n:
        kb = generate_random_key(1, 12)
        if kb not in seen:
            seen.add(kb)
            keys.append(kb)
    # Non-member probe set for the direct FPR measurement.
    probe_keys = []
    while len(probe_keys) < probes:
        kb = generate_random_key(1, 12)
        if kb not in seen:
            probe_keys.append(kb)

    print(f"\nN = {n:,} distinct keys, seed={seed}"
          + (f", {probes:,} non-member probes" if probes else ""))
    hdr = (f"{'K':>3} {'slots':>14} {'load':>7} {'collide':>9} {'rate':>9} "
           f"{'theory':>9} {'fc/query':>9}")
    if probes:
        hdr += f" {'fc_meas':>9}"
    print(hdr)
    print("-" * len(hdr))
    for k in k_list:
        slots = 1 << k
        table = set()
        collisions = 0
        for kb in keys:
            hv = hash_to_nbit(kb, k)
            if hv in table:
                collisions += 1
            else:
                table.add(hv)
        rate = collisions / n
        # E[collisions]/N for random placement: 1 - (1-(1-2^-K)^N)*2^K/N
        occ_exp = slots * (1.0 - math.pow(1.0 - 1.0 / slots, n))
        theory = (n - occ_exp) / n
        fc = n / slots            # expected false candidates per NON-member query
        row = (f"{k:>3} {slots:>14,} {n/slots:>7.3f} {collisions:>9,} "
               f"{rate*100:>8.4f}% {theory*100:>8.4f}% {fc:>9.4f}")
        if probes:
            hits = sum(1 for kb in probe_keys if hash_to_nbit(kb, k) in table)
            row += f" {hits/len(probe_keys):>9.4f}"
        print(row)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, action="append", default=None)
    ap.add_argument("--k", type=str, default="14,16,18,19,20,21,22,24,26,28,30,31")
    ap.add_argument("--seed", type=int, default=1234)
    ap.add_argument("--probes", type=int, default=0)
    a = ap.parse_args()
    ns = a.n if a.n else [20000, 26215, 200000]
    ks = [int(x) for x in a.k.split(",")]
    for n in ns:
        sweep(n, ks, a.seed, a.probes)
