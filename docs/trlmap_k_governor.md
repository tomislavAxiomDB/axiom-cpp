# TRLMap K-Governor: principled sizing of bitspace and output space

Status: design + staged implementation (2026-07). Sibling docs:
[trlmap_lookahead_registry.md](trlmap_lookahead_registry.md) (per-value widths),
[COMPACTION.md](COMPACTION.md).

## 1. Problem: sizing is reactive, so accuracy and fill are accidents

Each TRLMap level has a config `(bsp, la, vb)`:

- `bsp` = bitspace power. The level owns `2^bsp` slots; a key's top `bsp` hash
  bits pick its slot.
- `la` = lookahead bits. Each entry stores up to `la` discriminator bits
  (right-aligned, per-value *valid* width `w <= la` — see the registry doc).
- `vb` = value bits. The routing payload: which bucket the key maps to. **Not a
  filter — cannot be dropped.**

Two derived quantities drive everything:

- **Fill** `f = N / 2^bsp` = entries per slot. Positional cost (bitmap + chunk
  struct amortized over entries) is `C(f) = 1.13/f + log2 f` bits/key, minimized
  at `f = ln2 ≈ 0.69`.
- **Output space** `K = bsp + la` = total hash bits consumed for routing. If `U`
  is the number of distinct key hashes, negative-query FPR is approximately
  `1 - exp(-U / 2^K)`. Physical duplicate versions share the same hash prefix,
  so they increase mean candidates and probe work but not this hit probability.

Today the widen/narrow worker is **reactive and threshold-based**: a level
widens (`bsp+1`, halving fill) when fill exceeds ~0.70, narrows (`bsp-1`,
doubling fill) below ~0.30. `K` is set implicitly as `max_i (bsp_i + la_i)`.

Consequences:

- Levels settle *somewhere in the band* [0.30, 0.70], never at a target point.
  Measured: the dominant deepest level sits at ~0.36 fill and stays — the band
  cannot push it to 0.69. This is wasted chunk-table memory (`1.13/f` is ~2x its
  floor at f=0.36 vs 0.69).
- FPR is an *accident* of geometry. Measured ~0.28% — ~60x better than needed
  vs a 1% target — i.e. we overspend `log2(0.28%/1%) ≈ 1.8` bits/entry of
  lookahead on accuracy nobody requested, with no knob to reclaim it.

**Thresholds fundamentally cannot target a fill point.** To pin f=0.69 with a
narrow threshold you'd set it to 0.69, but narrowing *doubles* fill → 1.38 > 1,
impossible. A threshold defines a *range*; it cannot converge to a *point*.

## 2. The governor: set-point control from `(N, p)`

Replace the threshold trigger with a controller that computes the ideal geometry
directly from two inputs and drives each level toward it, using widen/narrow as
actuators.

Inputs:

1. `N_i` — each level's physical route count (already measured;
   `GetLevelPackedEntryCount`) for its memory-optimal fill, plus `U`, the map's
   distinct 64-bit key-hash cardinality (a 16 KiB HyperLogLog) for query FPR.
2. `p` — target FPR. The accuracy you actually want; becomes an owned dial.

Derived:

```
lambda_p = -ln(1-p)
K        = ceil( log2(U / lambda_p) )
cost_i(bsp) = packed_bits(N_i, K-bsp)
            + allocated_chunk_segment_bits(bsp)
            + chunk_lock_bits(bsp)
            + live_allocator_handle_bits(N_i, bsp)
bsp_i   = argmin cost_i(bsp)
la_i    = K - bsp_i
```

- `bsp_i` is chosen from the legal integer geometries using the bytes the
  representation requires. This includes 4,096-chunk segment rounding and
  allocator handles, rather than a continuous fill target. Block rounding
  and history-dependent allocator retention remain outside the model.
- `K` is the integral output space needed to hold negative-query FPR at `p`.
- `la_i` is the remainder. Deep/large levels (big bsp) get short lookahead;
  shallow/small levels (small bsp) get long lookahead — all sharing one uniform
  `K`. This is the Monkey-optimal allocation of a fixed bit budget across levels,
  made explicit instead of emergent.

This is exactly parts 2 and 3 of the sizing rule:

1. `entries == N` (on-disk copies) — **already satisfied for free** (measured
   ratio 1.000; compaction maintains it).
2. `K` tracks distinct hash cardinality `U` and `p` — the governor's `K`.
3. `bsp_i` minimizes live routing bytes for the physical population — the
   governor's `bsp_i`.

## 3. Payoffs

1. **Captures the deepest level (the memory prize).** Targeting f=0.69 narrows
   it off its 0.36 perch, ~halving its chunk count and taking chunk tables from
   ~3.69 toward ~2.3 bits/key — the bulk of the remaining memory win.
2. **Makes accuracy a dial.** Set `p` and the governor reduces `K` (drops
   lookahead bits) until FPR rises to `p`, banking freed bits. This is also the
   instrument for the bits/key-vs-FPR head-to-head vs RocksDB: sweep `p`, read
   off `(bits/key, FPR)`.
3. **Keeps FPR flat as the DB scales.** `K = log2(U/-ln(1-p))` grows with `U`,
   so FPR stays at `p` from toy scale to 1B. (The unified index also means FPR
   does not compound with run count — measured 0.28% identical under churn and at
   rest, vs RocksDB's per-SST blooms compounding to ~17.6% under the same churn.)

## 4. Mechanics

A control loop (the existing level-load worker) per poll, per level:

1. Read `N_i`, enumerate legal `bsp` values, and choose the one minimizing
   packed lookahead bits plus physically allocated chunk segments and locks.
   Keep >= 1 chunk (`bsp >= log2(kTrlSlotsPerChunk) = 10`) and at least one
   lookahead bit.
2. Step one migration toward target: `bsp_cur < bsp_target` -> widen;
   `bsp_cur > bsp_target` -> narrow. (One step/poll; converges geometrically.)
3. `la_i = K - bsp_i` follows from the widen/narrow la coupling.

Actuators are `WidenLevelBitspace` / `NarrowLevelBitspace`, both on the proven
reader-safe RCU layout-rebuild migration (measured 0 reader misses under churn).

### Stable-bottom capacity and K lifecycle

K is a population contract, never a tier-depth contract.  Publishing a new
physical tier records the K already required at that boundary; it does not add
one bit of speculative headroom.  A former `+1` at front insertion made a 1B
database behave as if its query population had doubled and forced the next
bottom fold to regenerate every resident route at an unjustified K.  Physical
tree growth may change the per-level `bsp`/`la` split and capacity, but only a
population threshold may advance their sum.

The current database has Put/update semantics but no Delete.  Its compact HLL
therefore remains a practical insert/update-only estimate of the population
used for the FPR contract.  It must not become a permanent lifetime-insert
counter: deletion will require deletable live-key population accounting.
Likewise, equal 64-bit hashes are not proof of key equality.  The physical
route representation deliberately preserves multiplicity for distinct input
keys with the same fingerprint so a future delete can retire one without
removing the other.  A deletion design must preserve that identity rule even
if it chooses conservative entry-count population (including duplicates) for
K.

A geometric bottom fold is a full-hash regeneration boundary. When its
resident population requires more quotient capacity **or the database has
crossed the next integral K epoch**, capacity preparation publishes the
complete bounded quotient jump before the fold starts and decrements the valid
width of the old witness by the number of promoted bits: those bits moved from
lookahead into the slot, so effective K is unchanged. It does not wait for an
eager whole-level copy. Each compaction route batch splits the old parents
named by its hashes into disjoint successor stores on first touch, then
emits/refreshed full-width witnesses there. The bottom fold's exact contract K
is applied to that prepared geometry, and completion replenishes the stable
value width and promotes the successor. This is the same long-standing
`widen now, replenish at regeneration` lifecycle; only the parent work is moved
under the compaction already scanning those hashes.

The K-only case is load-bearing. A stable bottom may remain at its last
full-hash-witnessed K while upper levels grow the database through later
integral K epochs; that is regeneration debt, not permission for an eager
whole-bottom rewrite. The bottom's population and stored witness do not change
during that interval. At the next bottom fold, its one lazy quotient widen
prepares the new capacity epoch and exposes a successor field at the current K.
The fold replenishes the complete field from full hashes, including a multi-bit
K gap. Between those causal boundaries there is no successor allocation and
therefore no persistent migration memory debt.

Drain diagnostics report that bounded state separately as
`K_FIELD_PENDING_LEVELS`, with the complete distance exposed by
`K_FIELD_PENDING_BITS` and `K_FIELD_PENDING_MAX_BITS`.
`K_FIELD_DRIFT_LEVELS` is reserved for an ordinary level lag or a stable bottom
whose field has fallen below its last witnessed regeneration floor. This keeps
the correctness gate strict without mistaking database growth between causal
prepare-at-fold/replenish-during-fold boundaries for a failed eager rewrite.

The migration state is parent-local: the existing old-parent authority byte and
chunk lock are sufficient. There is no per-entry generation bit, shadow route
population, or durable-witness dependency, so the K correction does not create
memory-amplification debt.

## 5. Open tensions (design review points)

- **Integer quantization.** `bsp` is integer, so achievable fills are geometric
  and segment allocation is discrete. The byte-cost enumeration handles both
  directly; there is no rounded continuous target to drift from.
- **Choosing `p` is policy.** Match RocksDB (~1%)? Stay conservative (0.1%)?
  Everything downstream (bits saved) flows from this number. Owned by us, not the
  governor.
- **Migration cost / thrashing.** A governor chasing every fluctuation in `N`
  migrates constantly (observed: transient fill swings during drain stalled
  compaction, since `Compact()` waits for a migration-free snapshot). The
  governor must target a *smoothed/stable* `N` and debounce: only act when the
  derived target persists for several polls. Debounce is therefore a
  prerequisite, folded into the governor rather than a separate step.
- **The `vb` floor.** `K` cannot shrink below `bsp + vb` (value bits are payload,
  not filter). At aggressive `p`, lookahead approaches zero and we hit the floor;
  the governor must clamp there rather than pretend to go lower.

## 6. Build staging

- **Stage 1 (this change): resident-byte targeting.** Worker computes
  `bsp_target` from `N_i`, fixed K, packed bits, segment bytes, and lock bytes,
  then steps toward it with a debounce, reusing widen/narrow.
  Delivers the deepest-level capture and the chunk-table win. `K`/`la` continue
  to follow the existing uniform-K coupling. Selected by config
  `trlmap_governor_fill_target > 0` (0 = legacy threshold mode).
- **Stage 2 (this change): maintain K for the FPR, balance bsp/la for memory.**
  The key fact: **FPR depends only on K, not on the bsp/la split.** A negative
  query lands in a slot with `fill = N/2^bsp` entries and false-matches each with
  prob `2^-la`, so `FPR ≈ fill × 2^-la = N/2^(bsp+la) = N/2^K` — bsp and la cancel
  into their sum. Therefore the governor factors into two independent decisions:
    1. **Maintain `K = log2(U / -ln(1-p))`** — the query-accuracy dial. The *sum*,
       agnostic to the split.
    2. **Split `K` into `(bsp_i, la_i)` per level to minimize memory** — the split
       is FPR-neutral but trades chunk tables (bsp/fill) against buffers (la).
  In the continuous approximation the memory optimum pins fill near 0.785
  (`C(f) = 1.133/f + log2 f + const(K)`), but production enumerates integer bsp
  and physical segment rounding instead. K only shifts the curve, so all K
  variation lands on la in the interior. At the boundaries it is genuinely a bsp/la balance:
  a deep level (big bsp) at low K hits `la ≤ floor` and must instead **raise fill
  (lower bsp)** to keep contributing to K; the vb floor and the 64-bit hash
  ceiling clamp the box too. So per level: minimize the exact resident cost,
  set `la = K - bsp`, then clamp `(bsp, la)` into the feasible box
  (`la ≥ la_floor`, `bsp ≥ log2(kTrlSlotsPerChunk)`, `bsp+la ≤ 64`).
  Actuators: bsp via widen/narrow (have them) + **la via a new la-repack
  migration** (bsp/slots/bitmap unchanged, only the entry stream repacks to the
  new bpe: on la decrease, drop the low `w-la_new` valid bits and clamp
  value_widths; on increase, widen the field with zero-pad headroom). Identity
  chunk mapping, so it is the simplest of the three migrations.
  Caveat: `FPR = N/2^K` is the steady-state floor (entries at full width);
  regeneration debt during migration makes FPR transiently worse, so the
  width-refill machinery must keep up with K.

Note: the bits/key-vs-FPR sweep can be *approximated* today without Stage 2 by
running at several static `la` configs and measuring `(bits/key, FPR)` per run.

## 7. Stage 1 measured result (2026-07, 2M load + 8M churn, target 0.69)

| config          | buffers | tables | fences | TOTAL | FPR   |
|-----------------|--------:|-------:|-------:|------:|------:|
| narrow off      | 16.64   | 5.22   | 0.94   | 22.80 | 0.28% |
| narrow 0.30     | 17.31   | 3.69   | 0.94   | 21.94 | 0.28% |
| governor 0.69   | 18.33   | 2.10   | 0.94   | 21.36 | 0.28% |

- Fills moved to 0.63–0.83 across all levels (was 0.16–0.42). Chunk tables
  −60% (5.22 -> 2.10). Green (0 misses), invariant exactly 1.000, FPR unchanged.
- Buffers ROSE +1.69: raising fill = narrowing = +1 lookahead bit/entry (K held
  constant). Net total −1.44, but the table win is partly offset.
- **The buffer rise is wasted accuracy.** We sit at 0.28% FPR vs a ~1% budget
  (~3.6x over-provisioned); the added lookahead buys precision we don't need.
  Stage 2 (drop K to the target FPR) reclaims it: ~1.8 bits of K ≈ −2.6 b/k of
  buffers, heading total toward ~18-19 and closing on RocksDB's ~16.3.
- Correction: the true fill optimum is `1.133 * ln2 ≈ 0.785` (the 1.133 bitmap
  coefficient was dropped in the earlier "0.69" claim). Negligible in practice
  (L4 quantized to 0.83 anyway); target 0.78 going forward.

## 8. Stage 2 measured result (2026-07, fill 0.78, FPR target 1%)

| config                | buffers | tables | fences | TOTAL | FPR   |
|-----------------------|--------:|-------:|-------:|------:|------:|
| governor fill only    | 18.33   | 2.10   | 0.94   | 21.36 | 0.28% |
| governor fill + p=1%  | 16.88   | 2.10   | 0.94   | 19.91 | 1.35% |

- K driven to a uniform 30 across all levels (L0 15+15 .. L4 23+7 = 30), fills
  0.63–0.83. Buffers −1.45 (la dropped ~1 bit/level). Green (0 misses), structure
  0 inconsistent, invariant exactly 1.000. la-repack migration validated under
  churn.
- **Regeneration-debt gap:** K=30 sets an FPR *floor* of `N/2^30 = 0.81%`, but
  measured is 1.35%. Level widths (mins 5–8) sit below their la fields (7–15)
  because values refill to full width only on recompaction, which lags under
  churn. So the governor sets the floor precisely; steady-state debt lifts actual
  FPR ~1.65×. To hit a precise target, aim K lower to absorb debt. For the
  bits/key-vs-FPR sweep, plot *measured* FPR, so precision is not required.
- The governor is now the complete instrument for the head-to-head: sweep `p`,
  read off `(total bits/key, measured FPR)`, overlay RocksDB swept by bloom bits.

## 9. Head-to-head vs RocksDB (2026-07, per-entry index weight)

Full sweep, figure, and harness: [fpr_sweep/](fpr_sweep/) — `fpr_plot.png` and the
reproducible `plot_fpr.py` / `rocks_fpr.cpp` / `run_sweep.sh`. Global FPR under
churn vs bits PER PHYSICAL ENTRY (space-amp divided out of both — the 1.45x is a
compaction property, not index weight).

- TRLMap curve sits below-and-left of RocksDB at every point.
- Matched index weight (~13.2 b/entry): ~8x fewer false positives.
- Matched accuracy (~0.03 mean FP): 4.5 b/entry leaner (12.7 vs 17.2).
- Whole-DB ~855 b/entry for both (data-dominated) — the win is free end-to-end.
- Root cause: RocksDB's per-SST blooms compound with resident run count (~18
  filters/negative here); the unified TRLMap does not — same FPR churn vs at rest.

## 10. Fill target removed (2026-10-05)

With an FPR target set, Stage 2 already took each level's bsp from the exact
resident-byte minimizer (`MemoryOptimalBitSpacePower`) given the level's
population and K; the configured fill (`trlmap_governor_fill_target`, 0.785)
did not enter that choice. It survived only as the governor's on/off switch,
the compaction-time hysteresis band, front-level birth sizing, replay sizing,
and the pre-merge capacity check. 0.785 was the continuous optimum `a ln 2`
for a 144-byte Chunk (a = 1.133 bits/slot); the Chunk is now 136 bytes
(a = 1.070), so it had drifted.

The knob no longer has any effect (the field remains only so frozen benchmark
adapters that assign it still compile). The governor runs whenever
`trlmap_governor_fpr > 0`.
Birth and replay call the minimizer. The capacity check uses the minimizer's
widen point, `TRLMap::kMemoryOptimalMaxFill = a` (1.07 entries/slot): beyond
it one more quotient bit always lowers resident bytes. The band is centred on
`TRLMap::kMemoryOptimalFill = a ln 2` (0.742). Both constants are derived
from `sizeof(Chunk)` and the per-chunk lock byte.

## 11. Allocator handles included in geometry cost (2026-10-23)

Each nonempty chunk's packed buffer also owns an allocator handle. The model
now charges `min(N, nominal_chunks) * TrlEntriesHandleSlotBytes()` bytes:
one live handle per populated chunk, bounded by the number of entries. This
is a conservative population-only bound, attained by dense maps. It excludes
unused segment-padding chunks. The allocator supplies its own handle size;
the current Rinne entry is 24 bytes, while direct-malloc builds report zero.

For densely populated, whole-segment maps, the slot coefficient is therefore
`a = 8 * (sizeof(Chunk) + 1 + handle_bytes) / slots_per_chunk`.
The pre-merge capacity bound and governor's hysteresis centre use this same
coefficient (`a` and `a * ln(2)`). With the current Rinne layout, `a` is
1.2578125 bits per slot. The 30-to-31 quotient-bit crossover moves from
1,149,239,296 to 1,350,565,888 physical routes, preserving K and the existing
tie-break toward the wider quotient at equal modeled cost.

This changes allocation decisions, not RSS or physical routing accounting:
those measurements already include resident handle-table pages. The model
charges live cells rather than previously touched free cells, so a smaller
chosen representation need not immediately reclaim allocator high-water
pages. Any throughput or resident-memory improvement requires measurement.
