# TRLMap vs the quotient family — structural classification and space accounting

For the paper's related-work / analysis section. Everything measured is labeled with its
run; formulas are exact. Written 2026-08-03 against the lazysegs + estimator-B tree
(commits `c7027ac`/`d0368b1` era); measured anchors: gate_lazy.log (100M full-verify),
t200b.log (200M), the RocksDB head-to-head (docs/handoff_2026_08_02_segments.md §6).

## 1. What the structure IS

TRLMap is a **quotient-style maplet** (filter + value payload), and mechanically it is an
**RSQF-shaped structure, not a classic quotient filter**:

| element | classic QF | RSQF | TRLMap |
|---|---|---|---|
| occupancy | `is_occupied` bit in slot | `occupieds` bitvector | per-chunk 1024-slot bitmap (`Chunk::bitmap`, trl_map.h:78) |
| run delimiting | `is_continuation` (marks non-first) | `runends` bitvector (marks last) | 1 bit per ENTRY, set = last of run (named "continuation" in code; semantics are RUNEND — invariant `popcount(bitmap) == count(bit==1)`, trl_map.cpp:156) |
| collision handling | linear-probe shifting, `is_shifted` | shifted remainders + runends | **none** — entries never cross slots; same-slot entries stack in a run |
| remainder storage | in the slot table | in the slot table | **dense packed buffer per chunk** (only occupied slots consume entry space) |
| lookup | cluster back-scan via 3 bits | rank(occupieds) + select(runends), blocked | rank over chunk bitmap (popcount prefix, trl_map.cpp:4266) + select over runend bits (64-bit word scan with `continuationBitMask`, :4274) — the RSQF algorithm |
| block anchor | — | 64-slot block + 8-bit offset (can overflow to scan) | 1024-slot chunk + exact `elementCount` (select is exact, never heuristic) |

Departures from RSQF, both favorable:
- **Dense packing**: an empty slot costs 1 bit (bitmap only), not `r + 2.125` bits.
  Consequence in §3.
- **Unbounded multi-entry runs** (several values per quotient across generations) fall out
  of runend delimiting; classic QF handles duplicates clumsily, RSQF needs CQF encoding.

The price: no shifting means inserts rebuild a chunk's packed buffer — O(occupied slots)
per touched chunk regardless of items landed — which is what the insert delta, the sorted
chunk-aligned sweep, and the bounded parallel rebuild exist to amortize
(docs/trlmap_insert_delta.md).

## 2. Metadata cost per key (exclude remainder/lookahead and value payload)

    classic QF : 3 / alpha
    RSQF       : 2.125 / alpha
    TRLMap     : 1/alpha (occupieds) + 1 (runend per entry) [+ 0.16 struct, see §6]

At the governor's fill target alpha = 0.785:

    classic QF 3.82   |   RSQF 2.71   |   TRLMap 2.27      bits/key

At RSQF's own habitat alpha = 0.95: RSQF 2.24 — a wash with TRLMap's 2.27. The honest
statement is not "we beat RSQF's metadata" but §3:

## 3. The real structural win: load-factor decoupling

RSQF stores remainders in the slot table, so headroom (empty slots) costs `r + 2.125` bits
each — which is why RSQF is always run near alpha = 0.95. TRLMap's per-key cost is
`(la + 1) + ~1.44/alpha`: only the bitmap scales with slots. Running at 0.785 instead of
0.95 costs TRLMap ~0.3 bits/key; it would cost an RSQF ~1.5 bits/key at equal `r`.

**The governor's 0.785 target — growth headroom, widen slack, generation churn — is
affordable BECAUSE of dense packing.** An RSQF cannot afford this operating point; the
fill optimum f = 1.1328·ln2 = 0.785 (per-entry cost la + tables minimized) only exists
because tables, not remainders, are the slot-proportional term.

## 4. Worked example: 5% false-match target

Filter-only, membership semantics (per-lookup P(false match) ≈ alpha/2^r, one filter):

    info-theoretic bound     log2(1/0.05)            = 4.32 bits/key
    optimal Bloom            1.44 * 4.32              = 6.23
    classic QF  a=0.75       (4+3)/0.75               = 9.33   (eps 4.7%)
    classic QF  a=0.785      (4+3)/0.785              = 8.92   (eps 4.9%)
    RSQF        a=0.95       (5+2.125)/0.95           = 7.50   (eps 3.0%; r=4 gives 5.9% — integer staircase forces r=5)
    RSQF        a=0.785      (4+2.125)/0.785          = 7.80   (eps 4.9%)
    TRLMap      a=0.785      4(la) + 1 + 1.44/0.785   = 6.83   (eps 4.9%)

TRLMap's filter sits at **parity with a theoretically optimal Bloom** while additionally
supporting inserts, value-scoped deletion, and generational churn — and ~0.7-1.0 under
either quotient reference. (Measured cross-check: at ~10.56 bits total incl. values+index,
whole-tree P(>=1 spurious) = 4.8%, vs rocks bloom 7.3% at 10.56 bits — head-to-head §6.)

## 5. Info-theoretic positioning (for the paper's honesty section)

- Static AMQ bound at 5%: **4.32 bits/key**. TRLMap filter-only measures ~6.3-6.8 →
  **~2 bits of daylight = the dynamism tax** (incremental insert at 0.8-1.1M puts/s,
  value-scoped removal, width decay/regeneration, two live generations mid-merge,
  navigable rank/select reads).
- Structures that don't pay the tax get closer, and we MEASURED one: **ribbon at 10.59
  bits hit P(>=1) = 1.16% vs our 4.8% at 10.56** (head-to-head, 100M, matched memory).
  Per bit, static ribbon wins. It is build-once: one insert = rebuild a run's filter; at
  our generation rates that is not an operating point, it is a different problem.
- Within the DYNAMIC quotient family, TRLMap's additive constant (2.27 vs 2.71/3.82) is
  a fraction of a bit off that family's practical floor. The remaining priced levers:
  chunk size 4x = -0.76 b/e (costs lock granularity — chunks ARE lock regions);
  succinct occupieds coding = -0.30 b/e (costs hot-loop read CPU). Both rejected as
  trades, neither is free leanness.

## 6. Honest asterisks (do not let the paper overclaim)

1. **The allocator is part of the price of dense packing.** Growable per-chunk buffers
   require handle indirection + online compaction (Rinne). The rinne-exact ledger prices
   the handle table at **1.73 b/e**, which sits OUTSIDE the 9.15 b/e routing figure. An
   RSQF's flat array has zero allocator overhead. A rigorous comparison must carry this
   line (it is partly chunk- not entry-proportional, and Rinne's RSS bound is its own
   contribution, but it does not vanish).
2. **Chunk struct overhead**: 16 B beyond the bitmap per 1024 slots (handle, counts)
   ≈ 0.16 b/key at 0.785, plus 1 lock byte/chunk (0.026 b/e measured). Included in the
   measured tables figure.
3. **FPR semantics differ across quotes.** QF/RSQF eps is per-lookup, one filter.
   Our headline 4.5-5.1% is P(>=1 spurious candidate) across the WHOLE TREE (mean
   spurious 0.057-0.075); per-level per-lookup numbers are stricter. Positive lookups
   see less (lazy newest-first descent stops at the hit): churn Gets measure fp ~0.019
   mean spurious. Never mix these in one table.
4. **Entries vs keys**: routing is per ENTRY; LSM space amplification puts entries/key at
   ~1.24 settled. Per live key: routing_bpk 13.95 measured. Quote both, labeled.
5. **The code's "continuation" bit is a runend** (set = last entry of its slot's run).
   Rename or footnote before publication; classic-QF readers will assume the opposite.

## 7. Value payload is at its entropy floor by architecture

A naive maplet pays log2(#runs) per entry. TRLMap pays per-LEVEL `valueBits` sized to the
level's live id range — and the growing bottom, which holds the large majority of entries,
pays **zero** (`valueBits=0`, single-generation level, run id lives in config). Graded
levels pay 2-3 bits where the value genuinely has entropy. Fences (the disk index) add
0.729 b/e vs RocksDB's measured 3.28 index bits/key.

## 8. Related maplet systems: SplinterDB and TurtleKV

Sources: Bender/Conway/Farach-Colton/Johnson/Pandey, "Time To Replace Your Filter"
(arXiv 2510.05518, local: /root/2510.05518v1.extracted.txt); Conway/Farach-Colton/Johnson,
"SplinterDB and Maplets" (SIGMOD'23, doi 10.1145/3588726); Astolfi et al., "TurtleKV"
(arXiv 2509.10714). Their numbers below are THEIR papers' claims on THEIR hardware
(Threadripper 7970x + Optane P4800X for Turtle; see the rocks-anchor note).

**SplinterDB's maplet** (SIGMOD'23): per-NODE, maps key -> SSTable id within the node.
Three of their design points and where we differ:

  - *Bits-are-bits sizing.* They size the maplet so its FPR budget equals the collective
    FPR of the g filters it replaces: "the bits that were used for FPR reduction are
    exactly used for the SSTable ids." This is the same fungibility our split-cancellation
    identity expresses (E[spurious] = n/2^K regardless of the bsp/la split): value bits
    and FPR bits trade one-for-one. Independent derivations of one observation — cite
    theirs, present ours as the exact per-structure form.
  - *Compact filters aggressively, data lazily.* Their maplet is updated incrementally on
    flush ("without accessing any present data from other SSTables") and REBUILT eagerly
    at maplet-compaction, so query fan-in stays low while data compaction is deferred —
    buying update throughput with data space amp, then buying the space amp back down via
    the maplet (their measured space overhead 15-61% update-heavy vs RocksDB's 80-117%
    and plain Splinter's up to 137%). AXIOM MAKES THE OPPOSITE BET: data compacts on the
    normal LSM cadence (sst_spamp 1.616 measured), and the maplet is never rebuilt — it
    is maintained across generations in place, which is what the width
    decay/registry/regeneration machinery is FOR. Their approach dodges the maplet-
    lifetime problem by rebuilding; ours solves it. This is the paper's sharpest
    architectural contrast.
  - *Pageable maplet.* Theirs can spill to disk and page back per-query (~1 IO). Ours is
    always-resident by design — affordable precisely because 11.3 b/e all-in is small
    enough to keep resident at 1B entries (~1.4 GB).
  - Scope: theirs is per-node and plural; TRLMap is ONE global structure that IS the
    entire point-read index. Their value ids are node-local (small id space) — the same
    entropy observation as our per-level valueBits, arrived at independently.

**TurtleKV** (2509.10714): TurtleTree (read/write-balanced B^e-style), quotient filters at
**20 bits/key**, read-memory/write-memory tuning knobs. Their YCSB eval: 400M records,
8B+120B, 16 threads, cache 48GB (= whole dataset) or 16GB; vs SplinterDB +16-25% mixed,
up to 40% point reads, 6x scans, 50% less space amp; both far ahead of RocksDB/WiredTiger.
Their high-memory read numbers (~1.2-1.3M ops/s) are DRAM measurements (dataset fits in
cache, zipfian); not comparable to our no-cache O_DIRECT uniform numbers without the
rocks anchor.

**The rocks anchor** (what makes cross-testbed ratios meaningful): RocksDB lands at
250-400k load/insert ops/s on Optane workstations AND on our 8-core virtio box — it is
software-bound at these scales. Ratios to rocks-on-the-same-box are therefore the
comparable quantity: Turtle load ~2.3x rocks (their box), axiom load 4.1x rocks (ours,
measured tonight at matched config, 1,088,767 vs 265,392).

**Structure-memory row for the paper** (per ENTRY, and per LIVE KEY at each system's
measured entries/key where known):

    axiom TRLMap          11.3 b/e all-in (filter+values+fences) = 13.95/live key @1.236
    RocksDB bloom+index   ~14.7 b/e = ~21.4/live key @1.458 (tonight, est_keys) — space
                          amp INFLATES filter DRAM, per-entry coupling (§6 point 4)
    TurtleKV              20 b/key quotient filters (their config; index separate)
    SplinterDB            sized to filter-parity (no absolute figure published; per-node)

**Scan honesty:** TurtleTree and SplinterDB scan natively (Turtle: 6x Splinter on E).
TRLMap contributes nothing to scans (hash-routed); a scan implementation is fences +
k-way merge with fan-in = live run count, and tiering's run count exceeds leveling's.
Workload E remains theirs; A/B/C/D/F are contested on point-read economics.

## 9. THE COUPLING the paper must not cross-quote (author-flagged, 2026-08-03)

The memory numbers and the write-amplification behavior are two faces of ONE structural
choice and may not be cited independently:

  - The pyramid is TWO merge stages deep (L0 -> t1 -> growing bottom) at every measured
    scale. Consequence A: ~93% of entries sit in the single-value bottom paying ZERO value
    bits, and entries/key is 1.24 — this is WHERE the 8.5-9.15 b/e and 13.9 bits/live-key
    come from. Consequence B: the fold batch B is small (~41.5M fixed-config), so bottom
    fold WA = N/B grows with N — measured 6.5x at 100M -> ~12x at 500M vs rocks' scale-flat
    ~20x (both measured; rocks live-iostat 662 MB/s at ceiling during 500M churn).
  - Fix paths and their memory price: ADAPTIVE memtable sizing (AdaptiveSetBytes, the
    design's intended mechanism — disabled by --fixed-run-size in every pre-2026-08-04
    scale arm, so those runs measured the ablation) preserves the memory profile: no new
    tiers, same single-value-bottom blend; B grows ~sqrt(N). DEEPENING (a t2 via the
    existing EnsureTierExists path) multiplies B by ~K_t but shifts ~40% of entries into
    value-bit-paying graded levels and pushes entries/key toward ~1.5-1.6: estimated
    +1 b/e blended and per-live-key ~13.9 -> ~15.
  - Rule: any WA claim under a deepened structure requires re-measured memory, and vice
    versa. The design triangle is fold-WA / read-fan-out / structure-memory; this design
    sits at the constant-fan-out corner, which the maplet is what makes viable (4.5-5%
    whole-tree FPR at ~2.27 metadata bits/key regardless of N — a deep tree cannot match
    the fan-out at any filter budget).

## 10. One-line summary for the abstract

A dynamic quotient-style maplet with RSQF navigation (rank+select over an occupieds
bitmap and inline runends), dense chunk-packed entries in place of in-table remainders
(1 + 1/alpha metadata bits/key ≈ 2.27 at the 0.785 fill optimum, vs 2.125/alpha RSQF,
3/alpha QF), load-factor-decoupled memory that makes growth headroom nearly free,
entropy-floor value payload, at Bloom-optimal filter density while sustaining ~1M
inserts/s — roughly 2 bits/key above the static AMQ bound, the measured price of being
dynamic.
