# HANDOFF 2026-08-02 — TRLMap segment reclaim, rinne realloc fix, RocksDB head-to-head

Written before a context compaction. Everything below is MEASURED unless marked otherwise.
Nothing in this document is committed; the working tree is dirty (`git diff --stat`: 16 files,
+2278/-103, some predating this session).

---

## 0. THE ONE THING TO DO NEXT

Make `TRLMap::AllocChunkSegs` allocate **only the page table**, not the segments.

```cpp
// src/trl_map.cpp — currently allocates EVERY segment eagerly:
Chunk** TRLMap::AllocChunkSegs(size_t num_chunks, size_t* num_segs_out) {
    const size_t num_segs = (num_chunks + kChunksPerSeg - 1) >> kChunkSegLog2;
    Chunk** segs = static_cast<Chunk**>(std::calloc(num_segs, sizeof(Chunk*)));
    for (size_t s = 0; s < num_segs; ++s) {
        segs[s] = static_cast<Chunk*>(std::malloc(sizeof(Chunk) * kChunksPerSeg));  // <-- drop
        for (size_t i = 0; i < kChunksPerSeg; ++i) new (&segs[s][i]) Chunk();       // <-- drop
    }
    *num_segs_out = num_segs;
    return segs;
}
```

WHY THIS IS THE NEXT STEP. Creating a new level triggers a layout rebuild, which calls
`AllocChunkSegs`, which materialises the destination generation at full width **before any
route arrives**. Measured at the worst-ratio instant of the best run so far:

```
L4 bsp27 fill=0.65    <- merge source, populated
L5 bsp28 fill=0.06    <- destination, JUST BORN, 268M slots = 64 segments = 37.7 MB, 6% full
```

That is the entire remaining peak. `attached == useful` reads 0 empty because `useful_segs`
counts a segment as useful if **one** of its 4096 chunks is non-empty — a very weak bar that
hides a slot space running at 0.309 entries/slot against a 0.785 governor target.

WHY IT IS SAFE NOW. Everything downstream already tolerates null segments — we built that
this session and it is exercised: `EnsureSegment` attaches on first write, `GetByHashInLevel`
short-circuits and null-checks, `ResetLevelSlot`, `ReleaseLevelSegments`, the migration walk,
serialization and `GetMemoryBreakdown` all skip nulls, and the `resized_empty_level` branch
was fixed after it SIGSEGV'd. The destination would then materialise exactly as compaction
fills it — the author's stated goal: "we don't need to preallocate a completely empty second
copy."

CAVEAT: 116 `ChunkAt` call sites exist and only ~8 were audited. Paths NOT exercised by
`--test-churn` (checkpoint/serialize, replay, narrow-repack) are UNVERIFIED against null
segments. Making `AllocChunkSegs` lazy widens null exposure from "released empty levels" to
"every not-yet-written chunk", which is a much bigger surface. Expect to find more sites like
:3022. Run with `AXIOM_TRLMAP_VALIDATE=1` and gdb ready.

Success criterion: peak `be_at_peak` collapses from ~10.6 toward the ~9.4 churn mean. If it
does not, the residual identifies what actually holds the peak up.

---

## 1. WHAT WAS FIXED AND VERIFIED (rinne realloc corruption)

**The long-standing TRLMap `contOnes==1` corruption is SOLVED.** It was never a TRLMap bug.

`PoolAllocator::Reallocate` (lib/rinne/src/pool_allocator.cpp:531) and `ReallocatePacked`
(:1404) published the destination block into `slab_rev` **before** `nt_copy` filled it. A
block fresh from `handle_table_.insert()` is unpinned and unlocked, so a concurrent donor-pull
could relocate it mid-copy; the byte-correct copy then landed in the abandoned stripe.

Caught in the act with `RINNE_REALLOC_AUDIT=1`:
```
REALLOC DEST RELOCATED DURING COPY: h=991778 new_h=991779 n=16 ci=1
  dp_pre  = class 2 slab 284 stripe 1020
  dp_post = class 2 slab 285 stripe 0
  srcBefore==srcAfter (source stable), dst==srcAfter (our copy landed correctly)
```
Fix: capture the rev slot at allocation, store it only after `nt_copy`; publish on the two
pre-copy exits too or the block is unreachable to compaction forever. Rejected the
`insert_locked` alternative because `lookup_and_remove` SPINS on `LOCK_BIT` — locking `new_h`
first creates a hold-and-wait edge that does not exist today.

Verification: 6/6 clean iterations under scheduler `none` at 1.73-2.00M w/s peaks (pre-fix hit
rate was 1-in-2 on that binary, 3/3 on an earlier one), plus 3/4 under mq-deadline before the
author stopped it. Throughput cost -0.5%, i.e. none.

CONSEQUENCE FOR OLD DATA: every axiom measurement taken before this fix ran on a binary that
silently corrupted routing, which moves FPR and probe counts. Pre-fix comparisons are suspect.

---

## 2. LAZY SEGMENT RECLAIM — state, results, and the race that nearly shipped

Gated behind `AXIOM_TRLMAP_LAZY_SEGS`, **default OFF**. Control arm reproduces the baseline to
the digit (attached 97 / useful 41 / empty 56, 2.13712 b/e), so the tree is unaffected unset.

### Results (100M load + 100M churn, 24 readers, same-binary arms)
```
                       control    lazy(poll)   lazy(prompt)
churn-window mean       10.365       9.369          ~9.4
churn-window max        16.159      11.330            —
post-drain settled      10.557       8.420          8.420
peak total maplet       305.0 MB    298.1 MB      297.0 MB
be at peak memory        9.604       9.459          9.013
WORST be at any peak       —        11.976         10.690
negative FPR (churn)    4.796%      4.917%           —
```
Full gate on the poll version: 3x `--test-batch-torture` rc=0; post-load sweep 100M
`missing 0`; at-rest sweep 100M `missing 0`; ordered-write verifier 0 stale/0 missing;
`system-FP 0`; `FORENSIC 0 missing`.

### What is implemented
- `EnsureSegment(lay, cidx)` — acquire-load fast path; `widen_mutex_` on the allocating path.
  Attach rate MEASURED 0.75/s, so the mutex is free.
- `level_writers_[kTrlMaxLevels]` + `LevelWriterGuard` — fixed array, never per-item.
- `ReleaseEmptyLevelSegments()` + `LazySegmentsEnabled()`; per-poll sweep in
  `LevelLoadWorkerMain`.
- **Prompt reclaim**: `ResetLevelSlot`'s `widen_mutex_` guard scoped to its body, then
  `ReleaseLevelSegments(level_idx)` after it drops (same lock — cannot be called inline).
- Batch insert and `InsertFromHash` used to `abort()` on a detached slot; both are now attach
  sites.
- `RebuildLayoutForConfigs` :3022 (`resized_empty_level`) null guard — it SIGSEGV'd without it.

### THE RACE THAT LOST 1733 ROUTES SILENTLY (v1) — do not reintroduce
`level_packed_entry_counts_` is a **POST-EMIT add** (`PutHashBatchSection` ~:4726 adds once the
whole section is written). A level going empty -> populated therefore has a window where its
chunks hold entries and the counter still reads ZERO. `ReleaseLevelSegments` gated only on that
counter, detached, and `~Chunk()` freed `entries_handle`.

**RCU does not help — it stops the writer faulting, it does not keep the data.**

No invariant tripped, no abort, nothing in the validator. The only signal was `miss=` in the
window line moving off zero (92 -> 1733). Control and every baseline are `miss=0`.

FIX: the writer registers in `level_writers_` **before** it loads the segment pointer; release
requires BOTH counters at zero. Both interleavings are then safe — release either sees the
registration and declines, or has already nulled the pointer, in which case the writer's own
load returns null and `EnsureSegment` gives it a fresh segment release is not holding.

---

## 3. WHY THE PEAK RATIO FLOORS AT ~10.6 (the live question)

Not reclaim lag — that is fully closed (`empty=0` at the peak). The residual is `tab_be` 3.647
of segments that are *nominally* useful but thinly populated, because the merge destination is
born at full width. See §0.

Tried and REFUTED: `--widen-ratio 1.0` (birth fill 0.357 -> 0.714, the ln2 optimum the governor
comment names). Produced **identical bsp/la sets** and worst `be_at_peak` 10.620 vs 10.690 —
0.7% apart, and 4% WORSE on absolute peak (308.8 vs 297.0 MB). The sizing formula is floored by
`bsp_new = std::max(bsp_new, src_bsp)` ("never below the settled source"), and in the observed
case the destination is born *wider* than its source anyway (L5 bsp28 vs L4 bsp27) because the
merged generation is expected to hold ~2x.

Author's proposal (not yet attempted): reassign L4 -> L5 and widen in place incrementally
rather than allocate-and-copy. The primitives exist (incremental migration bounded to
O(chunks in flight), RCU-safe half-migrated reads, `WidenLevelBitspace`). Two obstacles: a
merge consumes several runs and drops superseded entries, so only the largest input is
reshapeable for free; and compaction streams in KEY order while widening remaps in HASH order,
so they do not interleave naturally. The number that decides it is the fraction of a merge's
output entries coming from its largest input — extractable from the existing `[gb-ratio]` log
lines without a new run.

---

## 4. FILTER MATHS — settled this session

**E[spurious candidates per lookup] = n / 2^K, where K = bsp + la.**
A false positive needs the slot AND the lookahead to match, so E = (entries per slot) x 2^-la =
(n/2^bsp) x 2^-la. **The bsp/la split cancels exactly.** Consequences:
- `bsp -> la` does NOT halve FPR. It is neutral in expected spurious count. (I claimed 2x
  earlier; wrong.)
- The only real levers are raising K or reducing n.
- Exactness holds for the MEAN (`wasted-probes/get`); `P(>=1 spurious)` shifts slightly because
  the same expected count concentrates into fewer, longer runs.

Empirically: `fp` at the worst-bpe instants was 0.0106 (poll, 88 idle segments -> sparse, short
runs) and 0.0185 (prompt, all in use -> dense). So an earlier claimed inverse bpe<->FPR
correlation (r=-0.459) was picking up **reclaim lag**, not structure, and needs redoing on
churn-only, lag-free data before anyone believes it.

---

## 5. TRLMap BIT BUDGET (post-drain, settled)
```
filter_bpe 10.557 = buffers 6.829 + chunk tables 3.702 + locks 0.026
  of buffers:  filter payload (la + continuation) 6.572 + value payload 0.258
fences 0.729 sit OUTSIDE filter_bpe (they are our INDEX; routing_bpe 11.286 includes them)
```
Levers priced: chunk size 4x -> -0.76 b/e (costs lock granularity — chunks ARE lock regions);
succinct bitmap coding -> only -0.30 b/e and costs hot-path read CPU, skip it. Load factor is
NOT a lever — the governor already targets 0.785, above the ln2 optimum.

---

## 6. ROCKSDB HEAD-TO-HEAD — complete, at matched everything

At **equal filter memory** (~10.56 bits), 24 readers both sides, 100M+100M, no block cache,
direct reads, no data compression, 96-byte records byte-matched:

```
                 filter bits   fpr/check   FP per Get   index bits   P(>=1 per neg lookup)
axiom TRLMap        10.557          —         0.0166       0.729           4.796%
rocks bloom         10.560      0.7560%       0.0683       3.287           7.327%
rocks ribbon        10.591      0.1114%       0.0106       3.278           1.159%
```
Per bit: **ribbon > TRLMap > bloom**. We produce 4.1x fewer wasted reads than bloom; ribbon
produces 1.57x fewer than us. Our index is 4.5x smaller, so combined filter+index is 11.286
vs 13.85 — **18.5% less structure memory** than either.

Throughput/space at 24 readers, rocks' honest config (bloom 11.4, spamp 1.718):
```
axiom 699,711 w/s | 48,636 r/s | sst_spamp 1.616
rocks 380,674 w/s | 41,742 r/s | sst_spamp 1.718      -> axiom 1.84x w, 1.17x r, 1.06x space
```

### Traps found (each produced a wrong published number first)
- `diskMB` is NOT space amp — it sums every file in the data dir, live and obsolete, sampled
  inside a drain loop. Gave 2.636 vs a true 1.616. Use the new `DISKBYTES` line.
- Churn-done bytes over post-drain entries is a phase error — invented a "125.6 B/entry, 15%
  worse than rocks" that does not exist. axiom's SST is 98 B per 96 B record (varint framing
  only); the two engines have near-identical LSM shape and our byte win is encoding.
- Rocks at 32 readers, and every ribbon arm, are **deferral artifacts** — reads rise while
  space amp does (1.718 -> 2.760). Always carry the space column.
- `NewRibbonFilterPolicy` takes BLOOM-EQUIVALENT bits, a quality target, not a space budget.
  `--bloom-bits 11.4 --ribbon` builds a 9.48-bit filter. Ribbon's actual/configured ratio is
  also SCALE-DEPENDENT (0.83 at 8M keys/7 tables, 0.70 at 100M/114 tables) — calibrating on a
  small run and applying it to a large one produced a wrong setting.
- RocksDB `Statistics` at `kExceptDetailedTimers` halves read throughput and starves compaction
  (spamp 1.785 -> 2.973). Use `kExceptHistogramOrTimers` — tickers only, free.

---

## 7. MEASUREMENT DISCIPLINE THAT COST US TONIGHT

1. **Phase-match both sides of every ratio.** Most wrong numbers this session were a real
   numerator over a mismatched denominator.
2. **Sum components before calling anything a peak.** `tab_be` rose 28->83 MB while total FELL
   147->87 MB. I called it a spike; it was a 41% drop.
3. **`total_be` is meaningless mid-merge-commit** — the entry count collapses 128.6M -> 6.7M
   while tables persist, giving readings up to 105 b/e. Cut to the churn window.
4. **`--skip-verify` suppresses BOTH sweeps** (post-load and at-rest, ~95k keys/s, ~35 min
   total). That is why the route loss survived several arms.
5. **Instrument the function that actually runs.** `rinne_hrealloc` -> `Reallocate` (:531), NOT
   `ReallocatePacked` (:1404). A whole run's silence was mistaken for evidence.
6. **A running max beats a sampled one.** 5s sampling missed the true peak twice and led me to
   conclude peak memory always coincides with peak entries. 1s sampling with a running maximum
   refuted it immediately (a peak at 0.70x median entries).
7. Do not launch with `nohup` or bare `&` — use tracked background tasks. Two self-inflicted
   duplicate launchers produced an rc=137 that looked like a crash.

---

## 8. FILES TOUCHED THIS SESSION (all uncommitted)
```
lib/rinne/src/pool_allocator.cpp  realloc fix (both fns) + RINNE_REALLOC_AUDIT
src/trl_map.cpp                   EnsureSegment, level_writers_, ReleaseEmptyLevelSegments,
                                  LazySegmentsEnabled, per-poll sweep, prompt reclaim in
                                  ResetLevelSlot, :3022 null guard, segment telemetry counters
include/trl_map.h                 MemoryBreakdown fields, level_writers_, LevelWriterGuard
src/main.cpp                      DISKBYTES line, SEG per-window trace, SEGPEAK running max
bench/rocks_churn.cpp             --stats, FILTER (correct FPR denominator), FILTERMEM
                                  (actual bits/key + index bits/key)
bench/rocks_rthreads.sh           arm order (24 first)
```
Env flags added: `AXIOM_TRLMAP_LAZY_SEGS`, `AXIOM_SEG_TRACE`, `RINNE_REALLOC_AUDIT`,
and rocks `--stats`.

## 9. OPEN / NOT DONE
- #76 ioprio split. PRECONDITION CONFIRMED: mq-deadline honours ioprio, `prio_aging_expire`
  = 10000 ms, `read_expire` 500 / `write_expire` 5000 / `writes_starved` 2, and mq-deadline is
  free (-0.01% writes over 3 arms). `none` and kyber CANNOT honour ioprio. Not started.
- #75 `ComputeContractKeffs` SEGV — untouched.
- #77 `.trl` persistence at 56 bits/entry on disk vs 11.3 in memory — deferred by the author.
- Nothing committed. Decide whether `AXIOM_TRLMAP_LAZY_SEGS` becomes default-on only after
  the lazy-`AllocChunkSegs` work and another full-verify gate.
