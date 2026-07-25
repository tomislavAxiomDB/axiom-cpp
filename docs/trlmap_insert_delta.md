# Exact delta buffer for TRLMap inserts

Status: **designed, not implemented.** Measured justification below; the
implementation is the next step after commit `0017641`.

## The cost model (measured, not assumed)

`PutHashBatchSection` rebuilds every chunk a batch touches, and a rebuild costs
O(occupied slots in that chunk). Batch hashes are 64-bit and uniformly spread,
so any batch of appreciable size touches *every* chunk in the level. Therefore:

```
cost per call ~= S * fill * bitsPerEntry      (the level's occupied slots)
```

**independent of how many hashes the call carries.**

This was confirmed by intervention, not inference. Consolidating the route-flip
sweep from one call per output sstable to one call per capped group cut
`RemoveMatchingBatchFromLevel` from 7.29% to 1.66% of all CPU and dropped
`ShiftBitsLeft` out of the profile. Had cost been proportional to entries
inserted, consolidation would have changed nothing.

The corollary is that **batching is now exhausted**: after `0017641` there is
exactly one insert call per flush and one per merge. There is nothing left to
consolidate, and the per-call O(M) term is what remains.

Measured amplification at steady state (4 tiers, 83M entries, 29.5M live keys):
inserting ~700k routes into a level holding ~10M entries rewrites ~100 Mbit to
add ~7 Mbit — roughly 14x.

## Why this is the binding constraint

With the L0 id starvation fixed (`0017641`), steady-state arbitrary-write runs
at 540.3 MB/s = 73.3% of a bracketed 737 MB/s ceiling, and the weak windows sit
at 53-64% device with 7.3-7.7 of 8 cores busy. Zero stall events. High cores
with idle device and no stalls is an unambiguous compute-bound signal — unlike
before the fix, when high core counts were threads spinning on the id stall and
the cpu hypothesis could not be tested (an attempt to test it by removing ~6
points of index cpu moved throughput by zero, precisely because the real
constraint was elsewhere).

TRLMap is 35-43% of all cpu at steady state, and `PutHashBatchSection` alone is
22-25% of it.

## Design

Insertion becomes two-stage, the Bentley-Saxe / logarithmic method applied to
the index — the same log-structuring the LSM itself uses, one level down.

**Delta.** A plain exact map, `uint64_t hash -> small vector<uint16_t> values`,
capped at a fixed entry count. Flush and merge routes insert here. Cost is a
hash-map insert per route: O(1), no chunk rebuild.

**Lookup.** Probe the delta first, then the main filter, and union the candidate
value lists. One extra in-memory probe per Get — spends CPU, which we have
spare, rather than IOPS, which we do not.

**Fold.** When the delta reaches its cap, hand its whole hash array to a single
`PutHashBatch` per distinct value, then clear. The per-call O(M) cost is now
paid once per N flushes instead of once per flush.

**Removal.** A route-flip sweep must remove from the delta as well as main.
Trivial and *exact* in a hash map — no lookahead aliasing, so none of the
insert-before-remove alias protection is needed for the delta half.

## Why EXACT, and not a second quotient filter

A second CQF as the delta is the obvious design and it is the wrong one here.
It duplicates the chunk table, runend encoding, per-bucket lookahead width
registry, the widen/narrow/rela governor machinery, migration redirects, and the
removal path — in code that has produced route loss twice (once at
flush-threads 4, once as 112 read misses across a 20.7M-key sweep). The surface
area is enormous and the failure mode is silent.

An exact map has neither problem, and it is strictly better on FPR:

- it contributes **zero** false positives, so aggregate FPR does not degrade
- entries sitting in the delta are not yet loading the main filter, so main's
  fill (and therefore its FPR) is marginally *lower* while they wait

So this buys insert throughput without spending any of the FPR-vs-memory
budget — the thing that must not be compromised.

## Costs, stated honestly

**Memory.** ~10 flushes of headroom is ~14M entries. At `hash` (8B) + a small
inline value vector, call it 140-220MB. This is CONSTANT in database size, not a
data-scaling term, which is the line that matters for the memory bound. It is
still a large constant and should be a config knob with a documented default.

**Read path.** One extra hash-map probe per Get, ~50ns against a 4KB O_DIRECT
read. Note the read path is currently 1.024 page reads per probe with 0 wasted
reads at 5M — this must not regress it, so the delta probe has to be on the
fast path before any disk decision, not after.

**Recovery.** None. TRLMap is already in-memory-only and rebuilt from the
`.trl` files on replay, so the delta inherits exactly the same story: losing it
on crash is losing something already reconstructed from disk.

**Expected gain.** O(M) -> O(M/16) on 22-25% of total cpu at a 10-flush delta.

## Implementation order

1. Delta struct + insert path, delta always folded immediately (a no-op
   refactor that must leave FPR, avg candidates and read-amp bit-identical --
   this is the gate that proves the plumbing before any behavior changes).
2. Lookup probes delta then main; verify read-amp unchanged.
3. Removal path handles the delta.
4. Raise the cap, measure. Expect steady-state cpu to fall and device
   saturation to rise; if saturation does NOT rise, the constraint moved again
   and the next measurement decides, not the next guess.

Gate every step with the 5M full-verify protocol (post-load + at-rest existence
sweeps, `system-FP`, chunk structure, at-rest FPR to six digits). Both TRLMap
changes in `0017641` were proven output-neutral that way and this must be too.

---

# Addendum: the pipeline is serialized, and that is the bigger prize

Measured at steady state (churn, 150M arbitrary-write ops): 556.3 MB/s device
against a 700+ MB/s bracketed ceiling, and 6.75 of 8 cores. NEITHER saturated.
Per-20s windows alternate — 716.5 MB/s at 6.23 cores, then 365.6 at 7.57 — which
is the signature of a serialized dependency chain, not of either resource being
exhausted. If the pipeline overlapped properly, both would sit near their limits
simultaneously.

## CPU behind which I/O stalls

- `PutHashBatchSection` — the flush produces no pages during the index rebuild.
- `Memtable::SnapshotSorted` — a hard barrier: nothing can be emitted until the
  sort completes.
- ZSTD on each `.trl` segment.
- The route-flip sweep's insert+remove passes, which run AFTER the merge's
  writes finish and before its ids are freed.
- `LoadRunTrlHashes` decompress+sort.

## I/O behind which CPU stalls

- **`SortedRunReader::RefillBuffer` — a synchronous 1MB O_DIRECT read with the
  merge thread completely idle for its duration.** This is the big one.
- Rollover and end-of-flush `fsync`.
- Get-path 4KB reads (8 threads).
- `bmeta` / `vpmeta` / `.trl` loads at merge start.
- The 5ms WAL group fsync.

## The quantified one: reader prefetch

A ~500MB input run is ~500 chunk reads at ~3ms each (1MB at ~350 MB/s), so
**~1.5s of pure blocked time against a measured merge body of ~5.6s — about
27%.** The thread has work available throughout; it is simply waiting on a read
it could have issued earlier.

Bigger chunks do NOT help: the transfer is bandwidth-bound, so 500MB costs
~1.43s regardless of request size. Only OVERLAP recovers it, which requires a
prefetch thread — `posix_fadvise`/`readahead` are inert under O_DIRECT.

Design: two aligned buffers plus a prefetch worker. `RefillBuffer` waits on the
pending prefetch, swaps buffers, then immediately issues the next. The care is
in sst-file rollover: RefillBuffer currently advances `current_sst_index_` when
a read returns 0, so the prefetcher must track its own read position rather than
share the consumer's mutable state. Gate on merge-output equivalence, not just
missing-key counts — a mis-sequenced prefetch corrupts merge output rather than
losing a route.

## A self-inflicted regression to reconsider

Hoisting the flush's index insert to once-per-flush (commit `0017641`) cut total
CPU but converted many short index stalls into ONE long contiguous stall at the
end of the flush, during which that flush's async writer drains completely. That
trades pipelining for total CPU and plausibly explains why the four hot-path
commits netted only +2.9% (540.3 -> 556.3 MB/s).

The right shape is neither: run the index rebuild CONCURRENTLY with page
production. The rebuild needs only the hash list, and pages need only the
records, so given the hashes the two are independent — hand the completed hash
buffer to a helper thread and join before the flush reports completion.


---

# VERDICT: the exact-map delta is memory-indefensible. Do not ship it.

The design above is wrong for THIS system, and the number that kills it is one I
wrote down without comparing it to anything.

`unordered_map<uint64_t, vector<uint16_t>>` costs **~80 bytes per entry** (node +
vector header + a heap allocation for the value list). The main structure costs
**10.93 bits = 1.37 bytes per entry**, measured.

```
delta (exact map, as built)   ~80 B/entry    58x the structure it buffers
delta (packed hash+value)     ~10 B/entry    7.3x
main TRLMap level             ~1.37 B/entry  1x
```

So a 4M-entry delta holds in 320MB what the main structure holds in 5.5MB. The
trade on offer is: spend ~120MB of RAM to avoid re-running an O(M) rebuild, on a
project whose headline result is the memory bound. I had written "~140-220MB
CONSTANT, within the line the author drew" as though a constant were
automatically acceptable, without once dividing it by the per-entry cost of the
thing being buffered.

**This also explains why the textbook answer is a second quotient filter.** It
was rejected above on complexity grounds -- chunk table, runend, lookahead
registry, governor, migration redirects, removal path -- and that rejection chose
a 7-58x memory penalty in order to avoid engineering work. Wrong axis. A delta in
the LEVEL ENCODING costs ~1.4 B/entry, making the exchange ~1:1 and the idea
actually cheap; the complexity is simply the price of it being memory-honest.

## What is kept

The plumbing is representation-independent and stays, dormant at cap 0:
`PutHashBatch` -> `PutHashBatchDirect` indirection (the fold target), delta
candidates placed at the FRONT of the read candidate list (correctness: unfolded
routes are newer than any level and Get stops at the first hit), and the delta
purge in `RemoveRoutesByHashBatch` (else a folded delta resurrects a route to a
run whose files were unlinked). Any future delta reuses all three; only the
storage changes.

## Where the remaining wins actually are

With the exchange rate exposed, the O(chunk)-per-call term may not be worth its
price at all. Churn is device-bound at 571.6 MB/s, and of that the WRITE path is
only ~305 MB/s -- the rest serves 8 concurrent get-threads. So the levers that
matter are the ones that move BYTES, not cycles:

- WAL is ~48% of load-phase write bytes and ~26% of churn write bytes. `--no-wal`
  is an intended feature (legitimate for bulk loads per database.h) and is
  currently broken -- it exits after keygen. Fixing it is small.
- `.trl` files are 8.8% of sstable bytes.
- Write amplification measured 3.97x, matching `1 + log_K(N/M)`, so there is no
  anomaly to chase -- only the fanout/value-bits trade in
  docs/fanout_memory_tradeoff.md.
