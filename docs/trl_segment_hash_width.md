# `.trl` segment hash width

Status: **implemented and gated.** Replaces the fixed 64-bit hash record with a
top-bits prefix sized `roundup8(K + 8)`.

## What `.trl` is and what it cost

Every sstable gets a `.trl` sidecar holding the key hashes of the records in it.
The TRLMap is in-memory only, so these segments are what Replay rebuilds the
routing index from, and what a merge's route-flip sweep reads to decide which
routes to insert and which to retire.

Measured on a 29.5M-live-key steady-state database:

```
.sst    7,784.6 MB
.trl      681.6 MB     8.76% of .sst,  8.05% of (sst + trl)
```

At 9 bytes per record (1 width byte + 8 hash bytes) and ~2.8 versions per live
key across levels, that is ~83M records behind 29.5M keys — 24.2 bytes per live
key. The hashes are random, so ZSTD recovers nothing.

This matters because the write path is the saturated resource: churn writes
319.8 MiB/s against 328 MiB/s of write bandwidth the device delivers under
concurrent reads (97.5%). Bytes not written are the only throughput lever left.

## Why a prefix is sufficient

Everything that consumes these hashes reads only the **top K bits**, where
`K = bitSpacePower + lookaheadBits`:

- slot: `hash >> (64 - bitSpacePower)` (`GlobalSlotForHashAndValueWithLevels`)
- lookahead: the field immediately below it (`ExtractLookahead`)
- level: from the **value**, via `LevelForValue` — never from the hash

So for any stored width `W >= K`, zeroing the low `64 - W` bits changes no
computed value anywhere in the routing or removal path. This is bit-identical,
not approximately equivalent, and it is worth stating that strongly because the
original comment claimed the opposite ("any truncation aliases at exactly the
granularity that would delete a colliding live key's entry"). That is true of a
truncation below K. It is false at or above K, where the index already cannot
distinguish two keys sharing those bits — they are one entry, which is precisely
the structure's FPR.

## Why `K + 8`, and why it cannot be burned

A segment is stamped once, at write time, and must stay `>= K` until its run is
compacted away. K is not fixed: it grows with the database, because holding FPR
at a fixed bits-per-key needs more fingerprint bits as entries accumulate.

`roundup8(K + 8)` guarantees **8-15 bits of headroom** at every K. Tight
`roundup8(K)` does not: when K lands exactly on a byte boundary it yields zero
headroom, and the next widen invalidates every live segment. That pathological
case is the whole reason for the `+8`.

Eight bits of headroom is ~256x growth in the level. A `.trl` survives one
tier-fill — a single-digit multiple — and every flush and merge restamps its
segments at the then-current K with a fresh buffer. The growth rate and the file
lifetime are orders of magnitude apart, so the buffer is not a bet, and the
`min 24` floor only binds on very small configurations.

At today's measured geometry (bsp 21/24/26/25, la 9/6/4/5, K = 30 on every
level) the width is **40 bits = 5 bytes**:

```
                          bytes/rec   .trl        of device writes
today (1 width + 8 hash)      9      681.6 MB           —
+8 rule, width byte kept      6      454   MB        ~2.0% saved
+8 rule, width per-segment    5      379   MB        ~2.6% saved
(tight roundup8, no slack)    4      303   MB        ~3.3% saved
```

The remaining ~0.6% needs the per-record width byte hoisted to a per-segment
header. It is identical for every record in a segment; it is kept per-record for
now only because that is what makes segments written before a K change readable
after it, and hoisting it is a separate format decision.

## The trap: multiplicity is load-bearing

`LoadRunTrlHashes` used to `std::sort` then `std::unique`. At 64 bits that
`unique` was a provable no-op — in every pre-truncation log the sweep's hash
count equals the sum of its partitions' key counts **exactly**, because two
distinct keys never share a full 64-bit hash.

Truncated, it stops being a no-op and starts collapsing *distinct* keys that
share the stored prefix. That leaks a route, permanently:

- the flush inserts one route per key, using **full** hashes — two routes
- the sweep's remove pass, reading the deduped list, removes **one**
- the survivor is a stale route to a run whose files are gone: a wasted read on
  every future Get that aliases it, accumulating for the life of the database

Observed as a 4-route deficit in a 5M-key run before the fix (visible as
`route-flip sweep: keys=N` falling below the summed `partition ... keys=`).
The dedup is now gone; duplicates are handed through, and a duplicate removal
that finds nothing is explicitly tolerated by `RemoveRoutesByHashBatch`.

**Invariant to check in any future gate:** the sweep's hash count must equal the
sum of its partitions' key counts, exactly. Any deficit is a route leak.

## The unreachable case is loud, not silent

`TRLMap::CheckSegmentHashWidth` compares a loaded segment's stored width against
the current K and warns (with a counter, `NarrowSegmentEvents()`) if it is below.
Below K, removal matches on a shorter lookahead than the index stores, widening
the alias net past what the sweep's insert pass covered — the exact condition
`RemoveRoutesByHashBatch` documents as measured route loss (4-97 unrecovered read
misses per 50M churn run when that batch was sliced). A standalone test confirms
a width below K corrupts the lookahead in 98.5% of probes, so the tripwire guards
something real. It exists because "cannot happen" has been wrong twice in this
code.

The width itself is a monotone max over every layout ever built, refreshed in
`BuildLevelStatesFromConfigs` — including staging builds that later abort — so a
narrow, a rela, or a failed rebuild can only leave it too **wide** (wasted bytes),
never too narrow.

## Gates

- standalone bit test: 8M slot+lookahead comparisons identical at W=40 across all
  four measured levels; headroom 8-10 bits at every K including byte-boundary K
- `--test-trlmap-persistence`: 26,215/26,215 keys recovered after reopen (this is
  the Replay parser reading truncated records end-to-end; Replay already handled
  variable width — only `LoadRunTrlHashes` had hard-required 64)
- `--test-batch-torture`: 300,541 rounds / 327,400 checks / 0 failures
- `--test-tiered-db --num-insertions 5000000`: PASSED, 4.5M keys, 5 runs across 3
  tiers, 0 missing, 0 mismatched, 11.7433 bits/key routing, 10,000 negative
  probes with 0 false hits, tripwire never fired

Note that `--test-tiered-db` starts at bsp 14 / la 8, so K ramps from 22 upward
within a single load — a far faster K ramp than production, where the database
grows into its K. It is therefore the harshest available test of the buffer.
