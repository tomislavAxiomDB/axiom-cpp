# HANDOFF 2026-08-02 (late) — bottom-merge sizing, and the in-place reassign postmortem

Everything below is MEASURED unless marked otherwise. Nothing committed; tree is dirty.

---

## 0. THE NEXT TASK: insert-time duplication estimator ("estimator B")

**Why it is needed.** The bottom merge sizes its destination from
`n_k = ratio * (n_res + n_batch)`, where `ratio` is `tier_dedup_ratio_` — computed from the
PREVIOUS merge's `gained/inputs`. Two problems, one fatal:

  - it is one merge stale, so it runs high while the keyspace saturates;
  - on FIRST use it defaults to **1.00** (no dedup), and that is exactly the birth that
    bought an extra slot bit.

MEASURED at 100M, birth 3: `n_res=87,650,036 n_batch=38,976,920 ratio=1.00` → raw sum
126.6M, true output 100M. It took bsp28 = 64 segments = 37.7 MB and filled the whole
generation there before narrowing back to bsp27.

**Estimator A is DEAD — do not rebuild it.** I instrumented the merge to count exact
overlap and it added nothing: `intersection = n_res + n_batch - gained`, and all three are
already logged (`[gb-birth]` + `[gb-ratio] tier=2`). That IS `tier_dedup_ratio_`. The
information was never missing; only its TIMING is wrong. (My first cut also measured the
wrong quantity — `from_resident/out` = 0.50, which is just `n_res/out`, not an
intersection. Deleted.)

**Estimator B (the author's design).** Observe duplication as keys are INSERTED, when the
hash is in hand, so the estimate exists BEFORE the merge that needs it:

    P(match)        = P(true duplicate) + P(false match)
    E[false match]  = n / 2^K                     <- the same n/2^K that gives FPR
    true_dup_rate  ~= observed_match_rate - n/2^K

`n` and `K` are known per level analytically, and `docs/trlmap_lookahead_registry.md`
records `n/2^K` matching measured FPR to within 0.3% at 1e9 entries, so the correction is
solid rather than a fudge.

Placement: sample 1-in-N hashes on the graded-tier insert path, probe the bottom level,
accumulate matches per (source tier -> bottom) pair. Sampling keeps it off the hot path;
the state is one counter pair per level (per-config, never per-item).

**SAFETY — this is why it can be built without the caution the rest of tonight needed.**
An estimator only chooses `bsp`. It does not mutate entries, widths, values or route
lifetimes. A wrong estimate produces a wrong SIZE, which the governor's widen already
self-corrects. It cannot lose a route. The only real cost is probe CPU on the insert path,
which the sampling stride bounds. Do not conflate this with the write-path changes that
failed tonight — those mutated data; this reads.

Validate by logging the estimate next to the realised `gained/inputs` for several merges
before letting it drive sizing.

---

## 1. WHAT IS LIVE AND VERIFIED (keep)

Sizing, in `database.cpp` gb-birth path:
  - `kFlipSizingMargin = 1.10` — the projection must clear a power-of-two boundary by 10%
    before buying a bit. Asymmetric on purpose: one bit narrow self-corrects, one bit wide
    costs 2x slots for the entire fill.
  - **+1 clamp** — the destination may exceed the SOURCE's bsp by at most one bit, so a
    mispredicted birth cannot compound (the observed baseline walked 25->26->27 off
    successive overestimates while the population never changed).

RESULT at 100M: bsp sequence `26 -> 27 -> 28 -> 27` vs baseline `26 -> 27 -> 28 -> 28`.
Birth 4 (the 4.5%-over case) now holds at bsp27, so both bottom halves sit at bsp27 during
the transition: **32+32 segments = 37.8 MB, where the baseline held 64+32 = 56.6 MB**.
Birth 3 still takes bsp28 — it is 20% over, beyond what a safe blanket margin can absorb.
That one needs estimator B.

Verified 20M (full sweeps) and 100M (sweeps clean before I stopped it):
`Churn test PASSED`, both sweeps `missing 0`, invariant `entries == on-disk KVs` exact,
at-rest FPR 3.6589% / mean spurious 0.0454 — identical to control.

Also sound and independent of the reassign work:
  - `seg_attach_mutex_` — attach used to take `widen_mutex_` while holding a CHUNK LOCK,
    against the migration loop's widen->chunk order. A real ABBA, latent only because
    attach was rare (0.75/s). Order is now widen -> chunk -> seg_attach.
  - Resident bottom level identified by **occupancy**, not `2*bt + half` arithmetic, at BOTH
    the birth site and `consumed_bottom_slot` (database.cpp:3110). The arithmetic names the
    empty slot once an id moves.
  - Value ranges need only be NON-OVERLAPPING. Ascending-by-level-index was a
    construction-time tidiness check with no structural dependency (audited: only that check
    and AddLevel's append guard compare across levels; LevelForValue is a linear scan).
  - `EnsureLevelCapacity` — grows a level to hold a projected population, refusing to widen
    when any live value has < 2 lookahead bits left (never spend the last bit).

---

## 2. IN-PLACE REASSIGN — INERT, AND WHY (do not re-run these)

`AXIOM_TRLMAP_RELABEL` is default OFF **and** the decision site is additionally gated
`if (false && ...)`; the width transition is never armed. `LaMatches` with `wAlt=0` is
bit-identical to the original compare, so the dual-width code is dead weight, not active.

Three variants were built and measured; each failed for a distinct reason:

  1. **Skip re-inserting resident keys.** They keep their decayed lookahead width. At-rest
     mean spurious 0.0454 -> 0.1591 (**3.50x**), wmin 4 -> 2. Widening is K-NEUTRAL — the
     promoted bit moves from the lookahead field into the slot index (bsp+1, w-1) — so it
     never adds K, it only spends w. Control wins by re-inserting at the FINAL geometry,
     which derives a fresh full-width lookahead from the hash.
  2. **Replace chunk content in place.** Deletes routes before their replacements arrive:
     the merge streams ~8M-hash batches and the first batch to reach a chunk re-adds only
     its own share. `miss=108` transient, and a **3.70x entry LEAK** (99.8M entries vs
     26.9M on-disk KVs). Caught ONLY by the entries==disk-KV invariant — both sweeps read
     clean through it.
  3. **Dual-width transition** (park old width as `alt_width`, reset registry to full, let
     reads accept either). Correct in principle — a superset test cannot miss. Failed twice
     on placement: `alt_width` first lived on `LevelState`, which
     `BuildLevelStatesFromConfigs` REGENERATES from `LevelConfig` on every rebuild, silently
     dropping it (10,144,002 of 11,272,192 keys unreadable). Moving it to `LevelConfig` did
     not fix it either — 6,026,813 of 6,291,456 missing — cause not yet identified.

Root constraint behind all three: **width is a function of the VALUE**
(`docs/trlmap_lookahead_registry.md` §2, because runs are immutable), and a merge has TWO
live generations for its duration. The bottom's two halves are what supply the two bucket
ids and therefore the two widths. Reassign-in-place deletes one of those ids.

Also true and worth keeping: per-key `Compact` (insert-then-remove) IS safe for aliased
keys — the removal is value-scoped and retires one interchangeable entry, and each key's
own insert precedes the removal it triggers. The "all inserts before any remove" rule was
forced by `do_flip`'s ASYNC batching decoupling a key's insert from its remove, not by
hash-driven removal itself.

---

## 3. MEASUREMENT TRAPS HIT TONIGHT

  - **`be_at_peak` is a ratio and moves with its denominator.** Twice it "improved" while
    absolute peak bytes ROSE, because the peak sample landed at an instant holding more
    entries. Always quote peak MB, entries-at-peak and the ratio together.
  - **The entries==disk-KV invariant is the only check that caught the leak.** Both 20M
    sweeps reported `missing 0` while the map carried 3.70x the entries it should.
  - **Pre-existing, not ours:** `FENCE INVARIANT VIOLATION in bucket-NN: chunk ranges do not
    tile` appears in logs predating this work (widen10.log 11x, peak1s.log 8x) and in
    PASSING control arms. Worth its own investigation; not a regression.
  - **Do not `rm` a log the script is about to create** — a race left a run writing to a
    deleted inode with all output unrecoverable.
  - **Do not re-run a control arm** that was already measured on the same config this
    session. Control at 20M/memtable-mb 4: wmin=4, at-rest FPR 3.6589%, mean spurious
    0.0454, entries/disk-KV 1.00, miss=0.
