# Bounded idle-tail retention candidate

Authorization: 2026-09-25 user requested gating the discussed retention design
behind a policy decision and testing it. Parent comprehensive evaluation remains
open. Current Rocks/Splinter moving-popularity arms must finish unchanged before
build/test activity; no benchmark stop was requested.

## Decision and observed mechanism

Existing ON reversed phase: 540,111.923 Gets/s, active memtables 0, borrowed page
cache 607.03125 MiB. OFF: 585,064.923 Gets/s, active memtable allocations 254.31 MiB,
no borrowed cache. Recent logical IDs are favored after reversal. Idle release
explicitly seals a populated tail and drains it; that removes record residency.
Different load histories/topologies and no per-Get source counters prevent an
exact causal split. No isolated speedup is claimed yet.

First candidate separates draining sealed work from flushing a writable tail.
Opt-in `axiom.page_cache_idle_tail_policy=retain-bounded`; default `drain` remains.
Keep one nonempty partial active set only when its full growth reservation leaves
at least one viable successor's capacity. Keep its original pointer, WAL, ordinal,
writer eligibility and read lifetime. Discard the unused prepared successor and
unblock already sealed partial batches regardless of tail-retention decision.
Do not introduce a record cache or live-reservation resizing in this candidate.

## Dependency and invariants

- Idle sampler uses nonblocking active -> prepare acquisition. Set idle-drain
  before trying the prepare lock so a preparer waiting on a partial cohort can
  progress. Already-sealed cohorts publish, unregister, drain readers, physically
  destroy their storage, then return their existing reservation.
- A retained active tail stays writable; returning Put may execute without a
  timer. Sampling rearms preparation after writes resume; ordinary rotation also
  rearms it. Existing cache admission reclaims only missing loan bytes.
- Retention never changes TRLMap geometry, run capacity, routing, WAL format/order,
  shared Get/Scan ordering, or visibility. ForceFlush/Shutdown remain authoritative.
- No dirty eviction. No freed charge before physical release. The fixed floor
  stays separately funded; folds retain their non-borrowing workspace partition.
- Do not pretend current unused bytes inside a live reservation are lendable.
  That needs safe writer readmission and scan-memory accounting as a distinct
  implementation. This candidate intentionally retains the full promise.

## Acceptance and executable validation

1. Directed policy tests: legacy behavior, bounded tail, exact minimum headroom,
   saturated/single-generation refusal, empty/full tail, forced boundary.
2. Database tests in WAL off/on and ordinary/coflush/fused modes: read/overwrite/
   scan byte correctness, idle retention, no stranded sealed owners, actual loans,
   write-return reclaim, pinned reader lifetime, explicit flush, graceful reopen.
3. Deterministic partial-cohort/full-admission fixture: hold a reader on the first
   rotated set, stop automatic sampling, saturate remaining admission with modeled
   owners, invoke idle decision, require the singleton to publish and an independent
   write to finish before reader release. Charge must remain until reader release.
4. Preserve legacy idle-crash gates and existing pipeline/flush/close/routing tests.
5. Run native phased/content qualification, then fresh 5B forward/reverse/forward
   C:300s x3 using the same seed, theta, clients, 608 MiB pipeline, 64 KiB floor and
   target FPR as the completed ON/OFF controls. No extra control arm needed.
6. Report full-phase and settled rates, latency, memory/reservations, compaction,
   load/cleanup and validity. Success is measured benefit with intact correctness
   and budget, not merely passing a unit test or launching a benchmark. Investigate
   a negative result within authorization rather than manufacture a win.

## Status

Built and passed12focused/61regression tests. Native content/reopen and10M
forward/reverse/return qualification passed, including observed tail retention.
The post-run parser initially used absent `threadcount` instead of the configured
`runthreadcount`; fixed and regression-tested, preserving the original failure.
No native rerun was necessary: finished metrics revalidated with8clients and
unchanged source/binary hashes. A subsequent root-headroom preflight failure was
resolved by losslessly archiving inactive build objects, not deleting evidence.

Fresh5B benchmark actually launched2026-09-26T00:20:32Z:
/home/ubuntu/axiom-idle-tail.20260926.iowxiq_w/runs/axiom-on-iowxiq-w.
Unitaxiom-ycsb-eval-static-phases-iowxiq-w-axiom-on.service,runner64300.
No speedup claimed yet. Continue through cleanup and compare existingON/OFF.
No implementation commit requested; parent evaluation remains open.
