# TRLMap: Per-Value Lookahead Width Registry

Design for removing the per-entry lookahead-consumed bit and replacing it with
a per-value width registry — enabling lookahead regeneration ("temporal
regeneration") with zero per-entry tagging overhead.

Status: design. Measured anchors in this doc come from the 1B-entry fixture
benchmark (bsp 24 / la 10 / vb 3, three levels, settled at bsp 29 / la 5):
13.70 bits/key delivered RSS, measured FPR 0.0581 false values per query /
5.63% of queries with >= 1 false hit (1M never-inserted probes), matching the
analytic n/2^K at K = 34 to within 0.3%.

## 1. Problem

Each packed entry currently carries a `lookahead_consumed` bit:

    [continuation:1][lookahead:la][value:vb][consumed:1]     bpe = 2 + la + vb

The bit is a reservation for the regeneration design: when compaction rewrites
an entry with fresh full-width lookahead while its neighbors still carry
widen-shortened lookahead, Get must know each entry's valid width to compare
correctly. Today the bit is written as 0 by every insert path, copied verbatim
by migration, and read by nothing except DumpChunk (which discards it). It
costs 1 bit per key — about 125 MB at 10^9 keys — and buys nothing yet, and
as a 1-bit tag it could only ever distinguish two adjacent widths anyway.

## 2. Key invariant: width is a function of the value

A TRLMap value is a bucket (run) ID. Runs are immutable: every entry carrying
value `v` was inserted during the single bounded window in which run `v` was
written (one flush or one compaction output). Therefore the number of valid
lookahead bits is uniform across all entries sharing a value, and evolves only
through two events:

1. Run creation writes all of `v`'s entries at one point in the layout's
   history (the writer holds the keys, so it can extract any width).
2. A widen of `v`'s level strips exactly one stored bit from every existing
   entry of that level uniformly (split-repack promotes the MSB into the slot
   index — for every entry, whatever its value).

No other operation changes stored lookahead widths. Width is thus per-value
state, not per-entry state.

## 3. The registry

Per level, an array `width_of[2^vb]` mapping value -> valid lookahead bits.
Size: one small integer per possible value per level (fixture config: 8 values
x 3 levels = 24 slots). Maintained by two rules:

- **On widen of level L** (inside the same publication that swaps the layout):
  for every value routed to L, `width_of[v] -= 1` (floor 0). Correct because
  split-repack strips one bit from every entry of L, regardless of value.
  Non-widened levels are untouched (their chunks move by handle transfer;
  entries are bit-identical), so their widths are untouched — the registry is
  inherently per-level.
- **On run creation** (flush or compaction output allocates bucket ID `v`):
  `width_of[v] = la_full` for `v`'s level. This is the replenishment step:
  the writer extracts fresh, full-width lookahead from the key hash.

Because the registry is layout-adjacent state read on every Get/insert, it
belongs **inside the RCU Layout snapshot**, giving it the same torn-read
protection as the rest of the layout for free. The widen's decrement happens
in the successor snapshot it already builds.

## 4. Entry format and read path

The physical layout becomes fixed-width at the configured maximum:

    [continuation:1][lookahead:la_full][value:vb]            bpe = 1 + la_full + vb

The consumed bit is deleted. Generations with fewer valid bits store them in
the low positions of the fixed field; the surplus positions are zero. All
packed-stream arithmetic (fixed bpe, entry indexing, fast-scan masks,
split-repack) is unchanged in structure.

Get, per candidate entry in the slot run:

    w      = width_of[level][entry.value]
    match  = (entry.la & mask(w)) == (query.la & mask(w))

Both fields sit at fixed offsets, so there is no parse-order dependency (the
value is read first, then the mask applied to the already-unpacked lookahead).
One table lookup per compared entry, from a table that is a handful of cache
lines and effectively read-only between widens.

## 5. Insert path and the flush/widen race

An insert for value `v` extracts exactly `width_of[v]` lookahead bits (from
the hash positions immediately above the current bsp). This closes the one
race: a run mid-flush when a widen fires. Entries of `v` inserted before the
widen get uniformly stripped by split-repack like everything else; entries
inserted after must come in at the post-decrement width — which they do,
because the insert consults the registry in the same snapshot that carries
the post-widen layout. No mixed widths within a value, ever; no false
negatives.

(Implementation note: lookahead values must be carried in 64-bit-wide types
end to end. A uint8_t bottleneck in ExtractLookahead silently truncated
la > 8 configurations until 2026-07-16 — found by the in-practice FP probe as
an exact 4x FPR discrepancy. The registry design increases reliance on wide
lookahead fields; keep the plumbing 64-bit.)

## 6. Regeneration lifecycle

Compaction merging runs X, Y -> Z rewrites the entire populations of X and Y
under value Z at full width, then retires X and Y (their bucket IDs recycle
through the allocator; their registry slots are reset at next creation). So
the ordinary compaction the database already performs IS the healing pass:
old, narrow-width generations drain out of the map at exactly the cadence
compaction cycles the keyspace, and the level's effective K climbs back
toward bsp + la_full after every widen.

Contrast with bloom-filter LSMs: they also rebuild filters at every
compaction, but each rebuild reproduces the same fixed FPR forever. Here the
same I/O regenerates discrimination that widening spent.

## 7. Cost model and modes

Two operating modes on the same curve (fixture-shape numbers, n = 10^9,
settled bsp 29, measured overheads from the 2026-07-16 runs):

- **Frozen mode** (no regeneration; field width = current cfg la): after the
  consumed-bit removal, bpe = 1 + 5 + 3 = 9. Delivered ~12.7 bits/key at a
  measured 5.65% FPR that is permanent for the frozen K = 34.
- **Regenerative mode** (this design; field width = la_full = 10):
  bpe = 1 + 10 + 3 = 14. Delivered ~16 bits/key. FPR starts at the frozen
  value for freshly-widened generations and improves toward K = 39 as
  compaction cycles: 0.18% at full heal. A bloom stack needs ~17.6 bits/key
  for a fixed 0.18%, probed across F filters per lookup.

The registry itself is O(2^vb) per level — bytes; zero bits per key. The
consumed-bit removal is a straight 1 bit/key refund in both modes.

## 8. Persistence

Chunk serialization copies packed streams verbatim and carries no width
information, so the registry must be durable alongside the layout:

- Extend the layout log record (which already persists per-level configs and
  the legacy `lookaheadConsumed` global) with the per-level `width_of` table.
- Checkpoint/replay restores it with the layout before any chunk is
  deserialized.
- The legacy global `lookaheadConsumed_` and its ExtractLookahead adjustment
  are subsumed by the registry and should be deprecated in the same change.

## 9. Migration plan

1. Consumed-bit removal (valid independently, both modes): entry format
   change, pack/unpack sites, serializer version bump. -1 bpe immediately.
2. Registry plumbed into Layout snapshot + insert/Get masking, with
   `width_of` initialized to cfg la (behavior identical to today; registry
   exercised but degenerate).
3. Widen decrement + run-creation replenishment wired to the bucket
   allocator; la_full made configurable independently of initial la.
4. Persistence record + deprecation of `lookaheadConsumed_`.

Each step is independently testable; the FP probe harness measures the FPR
trajectory directly (probe after each compaction cycle: expected monotone
improvement from n/2^34 toward n/2^39 in the fixture shape).

## 10. Open questions

- Should `la_full` be a hard config, or adaptive (grow the physical field at
  a future rewrite epoch)? Adaptive requires a stream-format generation per
  chunk — deliberately out of scope here.
- Compact()'s removal matching must mask by the OLD value's width when
  matching entries to remove, and insert the replacement at the NEW value's
  width — both already implied by "consult registry per value," but worth a
  dedicated test.
- Whether Get should early-out comparisons for width-0 generations (match-all
  within slot) or treat them as slot-only discrimination; semantics identical,
  branch predictability may differ.

---

## Appendix: in-place generation flip (2026-08-02 session)

GOAL: a bottom merge keeps its resident entries where they are and retargets the level,
instead of filling a fresh sibling and resetting the old one. Saves the second slot space
(measured: a newborn bsp28 bottom is 64 segments / 37.7 MB standing beside its bsp27 source
for the whole fill).

### Why every naive variant failed

Width is a function of the VALUE (section 2), and a merge necessarily has TWO live
generations for its duration. The bottom's two halves are what supply the two bucket ids,
hence the two widths. Reassign-in-place deletes one of those ids, so one value would have to
mean two widths at once. Measured consequences of trying:

  - skip re-inserting resident keys  -> they keep their decayed width; at-rest mean spurious
    candidates 0.0454 -> 0.1591 (3.50x), wmin 4 -> 2.
  - widen more to compensate         -> widening is K-NEUTRAL (the promoted bit moves from
    the lookahead field into the slot index, bsp+1 with w-1), so it never adds K; it only
    spends w. Five reshapes took wmin 4 -> 0, at which point the lookahead carries NO
    information and a bare slot match is a candidate.
  - replace chunk content in place   -> deletes routes before their replacements arrive (the
    merge streams ~8M-hash batches; the first batch to reach a chunk re-adds only its own
    share). miss=108 transient, and a 3.70x entry LEAK (99.8M entries vs 26.9M on-disk KVs).
    Caught ONLY by the entries==disk-KV invariant; both sweeps read back clean.

### The design that works: accept either width during the transition

A reader does not need to know which generation an entry belongs to. Let the level carry
w_old and w_new and have the lookahead compare accept EITHER:

    entry_la == (q >> (la - w_old)) || entry_la == (q >> (la - w_new))

This is a SUPERSET test: no false negatives, so no misses at any instant. The only cost is
extra false positives while both widths are live, and that window closes when the merge
finishes and every entry has been re-witnessed at full width. Then w_old := w_new and the
compare returns to a single test.

Properties:
  - no per-entry tag (the `consumed` bit stays deleted -- see section 1)
  - no second bucket id, so the bottom keeps valueBits = 0
  - no key plumbed into the hot scan (GetByHashInLevel keeps its hash-only signature)
  - cheap to publish: two bytes and a flag per level, not an RCU layout rebuild

Sequence per bottom merge:
  1. widen the resident level to hold the merged population (EnsureLevelCapacity). NEVER
     downsize, and never spend a value's last lookahead bit -- refuse the widen instead
     (guard added this session).
  2. mark the level in-transition: w_old = current width, w_new = full.
  3. run the merge body. Every output key is re-witnessed, so each insert writes a FULL
     width lookahead derived from the real hash. Old entries still decode via w_old.
  4. collapse duplicates with the Compact path (insert one / remove one per old value) --
     NOT by wiping chunks. Per-key insert-then-remove is safe even for aliased keys: the
     removal is value-scoped and retires exactly one interchangeable entry, and each key's
     own insert precedes the removal it triggers. The historical "all inserts before any
     remove" rule was forced by do_flip's ASYNC batching, which decouples a key's insert
     from its remove -- it is not a property of hash-driven removal itself.
  5. flip identity (RelabelLevelValue, O(1) config swap), then clear the transition and set
     w_old = w_new.

### Constraints discovered, keep them

  - Level value ranges need only be NON-OVERLAPPING. Ascending-by-level-index was a
    construction-time tidiness check with no structural dependency (audited: only the check
    itself and AddLevel's append guard compare values across levels; LevelForValue is a
    linear scan). Demanding ascending order makes an id swap inexpressible, since swapping
    an adjacent ascending pair is always descending. Relaxed this session.
  - The resident bottom level must be identified by OCCUPANCY, not by `2*bt + half`
    arithmetic: once an id moves between levels the arithmetic names the empty slot. Both
    the birth site and `consumed_bottom_slot` were wrong; both fixed.
  - Attach must not take widen_mutex_ (chunk-lock -> widen vs widen -> chunk-lock ABBA);
    it has its own seg_attach_mutex_, order widen -> chunk -> seg_attach.
  - Identity flip must happen BEFORE the graded level is reset, or non-resident keys briefly
    hold a single route naming a run that does not contain them (measured miss=7).
