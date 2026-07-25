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
