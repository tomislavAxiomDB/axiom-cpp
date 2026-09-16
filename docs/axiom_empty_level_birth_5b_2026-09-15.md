# Empty-level generation birth without the merge dependency — 2026-09-15

Decision record for the load-pipeline objective (see
`HANDOFF_pipeline_2026-09-15.md`, section 15). Append-only; the terminal
outcome is at the end.

## Observed stall (evidence already on disk, no new capture)

Retained 773 ms reservation wait (`/mnt/nvme1/axiom-short-wait-profile.iPCV6Bjv`,
radix-staged run, T0 = mono 2496736.947693035 s). Joining its off-CPU events to
the run's `[axiom-phase]` records, per thread:

| Thread | Interval (s rel. T0) | What it was doing |
|---|---|---|
| axiom-flush 2999236 | −2.780 → +0.4786 | `clock_nanosleep` 1 ms retry loop inside `FlushMemtableSets` (3,118 sleeps); six `operator new` waits under `PublishIndependentEmptyLevelMutationLocked ← ResizeEmptyLevel` at −2.399, −2.388, −2.375, −2.266, −0.152, −0.146 |
| axiom-flush 2999233 | −2.388 → +0.5153 | `__lll_lock_wait` in `FlushMemtableSets` (= `trl_generation_birth_mutex_`) |
| axiom-flush 2999237 | +0.0001 → +0.5154 | same mutex wait |
| axiom-cmpct 2999241 | −2.730 → +0.270 producers, +0.270 → +0.423 route drain, +0.478 → +0.483 retirement | merge bucket-53 |
| log at ≈ −2.816 | | `[trl-lazy-widen-begin] level=7 parents=131072 from=27/9 to=28/8`, `[trl-active-incoming] level=7 … owner=189`: the merge's destination lazy widen |
| phase records | +0.515 | `flush.snapshot` for buckets 15, 14, 13 begin |

The holder succeeded in `ResizeEmptyLevel` at +0.478602, i.e. exactly when the
merge retired (its exclusive `RetirePublishedRouteSourceLevel` follows the
in-band route freeze at `compaction.cpp:10269`, held from transfer start to
retirement). The other two coordinators were the same cohort (buckets 13–15).

## Dependency chain

```text
foreground Put  <- active_set_mutex_ (rotator) <- MemtableBudgetController::Reserve
   <- old immutable set destroyed <- flush published <- routes inserted
   <- generation birth: ResizeEmptyLevel(l0_li, bsp0, la0) succeeds
        (a) unique_lock(width_freeze_, try_to_lock) fails while any route sweep
            holds the freeze SHARED (streaming route tasks during producers,
            the whole in-band transfer scope afterwards);
        (b) when the try-lock wins, PublishIndependentEmptyLevelMutationLocked
            refuses because shrinking the L0 level's slot count moves the
            baseSlot/baseChunk of the destination level whose lazy widen is in
            flight (cur->mig->modified_level = 7 in the episode). L0 levels
            are physically first in the slot space; every merge destination
            is after them. The existing lazy-widen test only covers the
            reverse (empty level after the migrating one).
   <- merge finishes (completes its destination migration, drops the freeze)
```

While the holder spins it owns `trl_generation_birth_mutex_`, so every flush
coordinator queues behind it.

Quantification from saved captures (coordinator thread-seconds of this class,
`clock_nanosleep < FlushMemtableSets` plus mutex wait, completed waits only):

| Capture | Window | Spin | Blocked behind spinner |
|---|---:|---:|---:|
| short-wait (radix-staged) | 10 s | 3.26 s | 3.42 s |
| range-ready slow | 40 s | 0.62 s | 0 |
| extent slow | 40 s | 5.19 s | 0 |
| domain slow | 40 s | 5.29 s | 9.25 s |

SLOT run.log: 720 first-slot L0 births (bucket % 8 == 0) out of 5,755 flush
sets; 743 merges with producers.begin→retire median 0.68 s, mean 1.66 s, max
93.8 s, sum 1,233 s of 1,690 s load. Only 26% of births start while a merge is
in flight versus 47% of other flushes (births are pushed to merge boundaries).
The governor never narrows (0 narrow actions); all 406 L0 lazy widens are
22→23, i.e. each birth narrows the recycled slot from 23 to 22 and the fill
re-widens it. The foreground stall summary shows `set_ns=4313 s` summed
writer time waiting for a set reservation (16 clients) and `flushid_ns=0`
(the L0 capacity/ID gate that pre-admission targeted never fired).

## Competing explanations considered

* L0 capacity/ID refusal (pre-admission): disproved by `flushid_ns=0` and zero
  staged jobs in the full pre-admission run.
* `DrainInsertDelta` / `NotifyBucketCreated`: both brief in every capture.
* Flush queue empty: the sets were queued (the coordinators were inside
  `FlushMemtableSets`, not in the queue wait).

## Change (candidate `axiom-empty-birth-source.3fjEjIeS`, built from SLOT)

Files vs SLOT: `include/trl_map.h`, `src/trl_map.cpp`, `src/database.cpp`,
`CMakeLists.txt`, new `tests/test_trl_empty_level_birth.cpp`. TRLMap
representation, K contract and memory bounds unchanged; harness untouched.

* `TRLMap::BirthEmptyLevel(level, bsp, la)` (new; `ResizeEmptyLevel` kept for
  the compaction caller and tests):
  1. nonempty / already-at-geometry answered from the RCU snapshot, no freeze;
  2. one exclusive try identical to `ResizeEmptyLevel`;
  3. if refused for (a) freeze busy or (b) migration base conflict and the
     recycled slot is not undersized (current bsp ≥ requested bsp), publish an
     **encoding-only** birth under the SHARED freeze + `widen_mutex_`: keep the
     slot count, set lookahead so bsp + la == requested K. No base moves, no
     storage replaced, level empty and writer-gated; same Layout-swap safety
     as `AddLevel`. This is the geometry the governor's lazy widen would give
     the level anyway once it fills.
  4. undersized slot / registered writer / pending retirement keep the caller's
     retry (refusal reason returned).
* `PublishIndependentEmptyLevelMutationLocked` reports its refusal reason.
* `Database::FlushMemtableSets` birth loop uses `BirthEmptyLevel`, records one
  saved-log phase record per birth (`phase=flush.birth.<outcome>`,
  `bytes=retries`, `elapsed_us=wait`) and a rate-limited stderr line for waits
  ≥ 100 ms.

Deferred, deliberately: never-narrow-at-birth policy (would also remove the
~406 L0 re-widens) is a policy change for the author; migration addressing by
level-local chunk index (would allow base-moving births during migrations) is
a larger TRLMap change not needed for the measured case.

## Test

`trl_empty_level_birth`: L0-like level physically before a bottom level with a
live lazy widen; old API refuses; undersized birth reports the conflict;
encoding-only birth publishes with bases and migration snapshot intact; under a
held shared freeze the birth settles on the calling thread (< 1 s); 200 births
under a sweeper thread all settle without the exclusive freeze; routes under the
new encoding are readable; completion adopts the birth; conservation and
negative-candidate sanity hold. Quiet-map exclusive path unchanged.

## Acceptance

Fresh 5B load + 1B A on the raw nvme2 pool against SLOT
(`axiom-raw-nvme2-5b-A1b.slot-storage.gV9RGh20`): load/A/cleanup times, <1,
1–2, 2–3, ≥4 GiB/s bands, host traffic, CPU, peak RSS, BPE/FPR, scratch/space,
and the new `flush.birth.*` distribution (how many births were encoding-only
versus resized, and residual waits).

## Results

### Run 1: empty-birth only (`axiom-raw-nvme2-5b-A1b.empty-birth.1REFNV6Q`, stopped at 840 s by user request)

Birth stall removed (617 births, 14 encoding-only, max wait 1.3 s once, median
microseconds) but matched-count elapsed tracked SLOT within a few seconds and
the sub-3 GiB/s totals were about even (270.8 s vs 279.3 s at 840 s). The
low-band time in this phase was found to be ~1 s dips every ~2.3 s in the
no-merge gaps with L0 at 0-7 runs, the device at average queue depth 1.8, 35 us
per write, 42% idle, and each lane's producer 52% blocked in buffer Acquire:
one blocking 32 KiB write per lane. Stopped to build the writer fix.

### Change 2: positional pooled lane writer with adaptive depth

`AsyncPageWriter::WriteMode::kDisjointOffsets`: SST lanes submit page-aligned
disjoint positional writes (`SubmitAt`, offset = pages already in the SST) to a
process-wide `PageWritePool` (48 threads, created once; `AXIOM_PAGE_WRITE_THREADS`).
Each writer keeps up to `depth_limit` writes outstanding and hill-climbs that
limit on its own completed bytes per second (window of 8 completions; step
+1/-1; periodic upward probe), bounded by the buffers it owns
(`AXIOM_FLUSH_WRITE_BUFFERS`, default 17 -> cap 16; 2 reproduces the old shape).
Successive writers seed from the last converged depth. Drain/publication
ordering unchanged. Memory: 17 x 32 KiB = 544 KiB per lane, ~2.1 MiB per
four-lane job, vs 256 KiB before. Sequential mode retained for other callers.
Tests: `async_page_writer` extended (positional correctness with permuted
submission, held buffer across Drain, alignment refusals, four concurrent lanes
with rollover through the shared pool). 28 gates passed.

### Run 2: empty-birth + deep writer (`axiom-raw-nvme2-5b-A1b.deep-writer.JXLXNgul`, complete)

| Metric | SLOT | Candidate |
|---|---:|---:|
| 5B load, s / M/s | 1690.35 / 2.958 | **1636.73 / 3.055** |
| 1B A, s / M/s | 628.06 / 1.592 | **647.77 / 1.544** |
| Cleanup, s | 10.49 | 10.34 |
| Sum of phases, s | 2328.90 | **2294.84 (-34.1, -1.46%)** |
| Peak RSS, KiB | 8,311,992 | 8,756,136 (+5.3%) |
| User / system CPU, s | 32625.87 / 6674.07 | 33598.93 / 6947.98 |
| Read / update p99, us | 387.07 / 10.59 | 483.33 / 11.00 |
| Final routing bytes excl. fences | 6,811,387,856 | 6,532,293,136 |
| Final physical routes | 5,188,454,434 | 5,146,401,595 |
| Final BPE excl. / incl. fences | 10.502 / 11.392 | 10.155 / 11.045 |
| Negative-query FPR | 0.035683 | 0.035683 |
| Settled allocated storage, bytes | 796,359,917,568 | 789,461,336,064 |
| Peak occupied storage, bytes | 1,340,823,568,384 | 1,439,817,531,392 |
| Load: <2 / 2-3 / >=4 GiB/s seconds | 257.8 / 249.6 / 1092.5 | 167.7 / 216.5 / 1167.7 |
| Load: host read / write GiB | 3184.1 / 4647.6 | 3245.0 / 4714.7 |
| Load: merges retired / flush sets | 689 / 5316 | 637 / 4921 |
| A: host read / write GiB | 1097.2 / 174.7 | 1162.5 / 228.6 |
| Foreground set-reservation stall, thread-s | 4313 | 1309 |
| Rotation stall, thread-s | 262 | 56 |
| WAL-ring stall, thread-s | 3086 | 4750 |
| Pacing backpressure, thread-s | 11175 | 11200 |
| Births: resized / encoding-only / no-op | n/a | 274 / 15 / 594; 8 waits >= 100 ms, max 410 ms |

Matched-count parity checks during load (same host bytes within ~1%): -16.9 s
at 1157M, -48.7 s at 3052M. Leads of 118 s and 343 s at 2657M and 4626M were
deferred large merges and were paid back before load end.

Interpretation. The flush-side stalls are gone (set-reservation -70%) and the
load is 3.2% faster with more work done. The load now outruns compaction: it
ends with 52 fewer merges retired, +99 GB peak occupied storage and +467 MB
live routing at the peak-RSS instant (memtable reservation at that instant is
255 MB lower than SLOT's). Workload A pays that debt: +65 GiB reads, +54 GiB
writes, read p99 +25%, +19.7 s. Net end-to-end -34.1 s. The remaining foreground
stalls are pacing sleeps (unchanged ~11.2k thread-s; the pacer holds writers to
the observed drain rate even when flush and device are idle) and WAL-ring
backpressure (+54%), with the A-phase compaction debt as the new cost to manage.
Open decisions for the author: (1) pacing in the slowdown band while flush has
idle capacity; (2) peak-RSS/peak-storage growth from compaction lag; (3) whether
the compaction side (route workers 24, merge producers) should be admitted more
aggressively now that flush is no longer the L0 bottleneck.

### Change 3: pace to flush capacity (2026-09-16)

Live sampling of the deep-writer run's 16 load threads (passive /proc wchan,
15 s): in no-merge low-bandwidth windows 42% of thread time was in the pacer's
`hrtimer_nanosleep`, 10% futex, 45% running, while the device sat at QD 1.5 and
flush had ~0.5 jobs in flight. `FlushServiceRateEstimator` divides retired bytes
by time-with-a-job-active; under-supplied that is wall time, so the "observed
drain rate" equals the arrival rate and the pacer pins writers where they are.

Fix: the estimator also reports a per-job service rate (`Sample::job_bps`, EWMA
of one job's bytes/duration). `ApplyWriteBackpressure` paces to
`max(aggregate, job_bps x min(flush_threads, max_immutable_sets))`, then the
existing floor and L0 admission divisor. Stop gate and reservation cap
unchanged; both SLOT and every candidate already peak at the full 637 MB
memtable reservation, so this adds no memtable memory. Test: `flush_service_rate`
gained a serial-vs-saturated case. 29 gates passed serially.

Effect, live: pacer sleep in low gap windows 42% -> 8.8%, load threads 79%
running there; during merges still 34% sleep (L0 divisor while the device is
90% busy). Client CPU 1.91 us per insert (harness + Put).

### Run 3: birth + deep writer + capacity pacing (`axiom-raw-nvme2-5b-A1b.capacity-pace.O6YhJ71Q`, complete, exit 0, PASS)

| Metric | SLOT | Run 2 (deep writer) | Run 3 (+ capacity pacing) |
|---|---:|---:|---:|
| 5B load, s / M/s | 1690.35 / 2.958 | 1636.73 / 3.055 | **1596.51 / 3.132** |
| 1B A, s / M/s | 628.06 / 1.592 | 647.77 / 1.544 | 657.94 / 1.520 |
| Cleanup, s | 10.49 | 10.34 | 9.95 |
| Sum, s | 2328.90 | 2294.84 | **2264.40 (-64.5, -2.8%)** |
| Peak RSS, KiB | 8,311,992 | 8,756,136 | 8,725,396 (+5.0%) |
| User / system CPU, s | 32625.87 / 6674.07 | 33598.93 / 6947.98 | 34441.84 / 6953.21 |
| Read / update p99, us | 387.07 / 10.59 | 483.33 / 11.00 | 517.89 / 11.13 |
| Final BPE excl. / incl. fences | 9.618 / 10.486 | (10.155 / 11.045 by log parse) | 9.445 / 10.314 |
| Negative-query FPR / false cand. per 1M | 0.035683 / 37,667 | 0.035683 / 37,361 | 0.035683 / 37,577 |
| Peak occupied storage, bytes | 1,340,823,568,384 | 1,439,817,531,392 | 1,393,663,410,176 |
| Load: <2 / 2-3 / >=4 GiB/s s | 257.8 / 249.6 / 1092.5 | 167.7 / 216.5 / 1167.7 | 125.3 / 218.1 / 1150.6 |
| Load: host read / write GiB | 3184.1 / 4647.6 | 3245.0 / 4714.7 | 3180.5 / 4645.1 |
| Load: merges / flush sets | 689 / 5316 | 637 / 4921 | 658 / 5109 |
| A: host read / write GiB | 1097.2 / 174.7 | 1162.5 / 228.6 | 1186.2 / 247.1 |
| Pacing / set / rot / WAL-ring stalls, thread-s | 11175 / 4313 / 262 / 3086 | 11200 / 1309 / 56 / 4750 | 9445 / 1478 / 70 / 5348 |

(BPE row: SLOT and run 3 from the final memory sample's routing_bytes and
physical routes; run 2's figures were parsed from the routing-sample log line
and are not directly comparable to that column.)

Matched-count parity: -19.9 s at 1398M and -54.3 s at 3077M with host bytes
within 1%. Load bytes equal SLOT's (3180/4645 vs 3184/4648 GiB) in 94 s less.
Peak RSS at 1553 s: routing 5868 MiB (SLOT 5610 at its peak), memtable
reservation 486 MiB (SLOT 608): the +404 MB is live routing from compaction
lag, as in run 2. A carries the same lag: first 180 s of A wrote 96.8 GiB
(SLOT 53.5) and read 341 GiB (317); read p99 +34%; A +29.9 s.

Remaining foreground stalls after change 3: pacing 9445 thread-s (now almost
entirely inside merge windows, L0 divisor with the device 90% busy) and
WAL-ring backpressure 5348 thread-s (rising as writers speed up; the WAL write
pipeline is capped at 4 active writers and the frozen runner's validator
asserts that cap).

### Where the remaining time is (from run 2/3 data)

Load host I/O is ~7960 GiB; the device's p90 combined rate is 6.5 GiB/s and
p99 7.2, merge windows run at 5.5 (90% busy, QD 44). At 5.5 GiB/s the byte
floor is ~1450 s; run 3 is 1597 s. Merges >= 10 s (top: 253 s L3->L4 at 565
GiB input, 103 s, 87 s, 42 s) sum to ~630 s with the foreground at ~1M/s: the
device-bound regime. Bytes: WAL 771, L0 SST 675 written + 675 read, merge
outputs 2953 written + read again: ~6 writes and ~4 reads per record. Exact
carry already skips one cohort in eight at tier 1 (266 bypasses, 690 GiB
avoided); only 9 at tier 2. Further gains beyond ~150 s need fewer bytes per
record (tier count / K, bottom policy, WAL share) or eager deep-tier merges in
idle windows (same bytes, moved off the critical path): author decisions.

### Run 4 (repeat of run 3's binary, `axiom-raw-nvme2-5b-A1b.capacity-pace-repeat.ujkzviQW`): livelock, stopped

Requested as a repeatability run. At ~55 s the foreground fell to ~320
inserts/s and stayed there; memtable pipeline empty (0 immutable sets, flush
idle), device idle, 10 route + 2 partition workers at 100% CPU, TRLMap
staging/retiring counters frozen across samples. Stopped by exact PID-bound
request at 09:46:33Z (FAILED/143), permissions restored by receipt
(`axiom-capacity-pace-repeat-5b-queue.p5FHcm7K/permission-restoration.env`).

A 5 s perf sample (no ptrace; `.../livelock-profile/perf.data`) put 99% of
samples in `PoolAllocator::Reallocate` / `Deallocate`: 57% on the scan-slot
CAS loop (`pool_allocator.h:320`), the rest on the donor bitmap scan
(`pool_allocator.cpp:845`, `:898`), reached from `MaybeShrinkChunkEntries`
during `RelocatePublishedHashBatchWidthFrozen`. Mechanism: after a donor scan
of the base slab sees only transient skips (another mover's donor-lock bit or
handle LOCK_BIT), the code retried unboundedly with only a `pause`. With many
concurrent movers over a nearly drained base slab none ever won a pass. This
is pre-existing Rinne code; the faster load raised the collision rate.

Change 4: `kDonorTransientRetryLimit = 256` with pause-then-`sched_yield`
backoff in `Reallocate`, `Deallocate`, `ReallocatePacked`; on exhaustion the
freed stripe takes the existing "nothing to pull" gap path (a later mover
fills it). No memory-bound change; a hole in a non-base slab is the same state
the gap path already produces. Test `rinne_donor_convoy` (32 threads, 7/8 of a
small population freed, concurrent shrink/grow/free/alloc with payload checks,
60 s watchdog): 819,200 moves in 0.19 s. 31 gates passed serially.

Run 5 (`axiom-raw-nvme2-5b-A1b.capacity-pace-r2.hl76vBBP`, binary f2f6cac0…):
launched 09:56:42Z as the repeat of run 3 plus this fix. Complete, exit 0, PASS:

| Metric | SLOT | Run 3 | Run 5 (repeat + allocator fix) |
|---|---:|---:|---:|
| 5B load, s / M/s | 1690.35 / 2.958 | 1596.51 / 3.132 | 1625.23 / 3.076 |
| 1B A, s / M/s | 628.06 / 1.592 | 657.94 / 1.520 | 649.40 / 1.540 |
| Cleanup, s | 10.49 | 9.95 | 8.83 |
| Sum, s | 2328.90 | 2264.40 (-64.5) | 2283.46 (-45.4, -2.0%) |
| Peak RSS, KiB | 8,311,992 | 8,725,396 | 8,868,912 (+6.7%) |
| User / system CPU, s | 32625.87 / 6674.07 | 34441.84 / 6953.21 | 34953.99 / 6929.77 |
| Read / update p99, us | 387.07 / 10.59 | 517.89 / 11.13 | 499.20 / 10.99 |
| Final BPE excl. / incl. fences | 9.618 / 10.486 | 9.445 / 10.314 | 9.373 / 10.243 |
| FPR / false cand. per 1M | 0.035683 / 37,667 | 0.035683 / 37,577 | 0.035683 / 37,525 |
| Peak occupied storage, bytes | 1,340,823,568,384 | 1,393,663,410,176 | 1,417,739,763,712 |
| Load: <2 GiB/s s / host read / write GiB | 257.8 / 3184 / 4648 | 125.3 / 3180 / 4645 | 168.1 / 3211 / 4679 |
| A: host read / write GiB | 1097 / 175 | 1186 / 247 | 1166 / 236 |
| Pacing / set / WAL-ring stalls, thread-s | 11175 / 4313 / 3086 | 9445 / 1478 / 5348 | 9147 / 1477 / 5235 |

Repeatability: runs 3 and 5 differ only by the allocator retry bound and show
load 1596.5 vs 1625.2 s (1.8%), total 2264.4 vs 2283.5 s (0.8%). Treat ~30 s
of load / ~20 s of total as the run-to-run band; both beat SLOT on the total.
A repeats the compaction-debt pattern (+59-72 GiB writes in A, read p99 +29-34%).

### Change 5: WAL rotation and group-sync barrier without drainer stalls (2026-09-16)

Gap-window insert rate (device idle, no merge, flush keeping up) measured
4.97M/s against the ~5.7M/s needed to fill 2.5 GiB/s of flush writes. Load
threads spent 10-12% of gap-window time in `nanosleep` inside
`WalRingEnqueue` (ring full) and ~10% in futex waits. The ring (8 MiB, 32768
cells) holds ~6.6 ms of inserts at 5M/s; the single drainer thread emptied it
except when it blocked on device I/O itself:

1. Rotation (`kind == 1` cell): synchronous `WAL::Close()` on the drainer =
   drain 4 in-flight 64 KiB blocks + publish tail + footer + two volume
   syncs + join 4 writer threads, then the successor created 4 more threads.
2. Group-sync barrier every 5 ms (`TryScheduleWalSync`): the drainer called
   `Flush()` = wait for all in-flight blocks, then write the tail, before
   handing the sync thread a duplicate descriptor.

v1 (run 6, binary in `axiom-wal-handoff-5b-queue.UVtkNtwx`): one
`WalWritePipeline` per drainer survives rotations (`ReleasePipeline` ->
`SetSparePipeline` -> retarget at first flush); footer/fsync/close of the
rotated file move to a new `axiom-walret` thread (`EnqueueWalRetire`,
`WaitWalRetired` before any WAL file removal, `StopWalRetireThread` before the
final close); the barrier publishes only the staged tail and hands the sync
thread a completion mark (`Mark`/`WaitCompleted`) instead of draining. Two
drainer waits remained: rotation still drained the pipeline before hand-off,
and the barrier's tail write was synchronous behind a loaded device queue.

v2 (run 7): no device wait on the drainer at all.
- Rotation: `ReleasePipeline` appends the footer to the stream, submits the
  unwritten stage bytes as a final short block (`Detach`), and hands the
  pipeline over with the old file's blocks still in flight; each block
  carries its own descriptor (`Slot::fd`, `from`, `length`). The successor
  adopts with `AdoptFile` (no drain). The retire helper's `Close()` only
  waits for that file's blocks (`WaitFdIdle`), syncs and closes. Ordering:
  the old file's whole stream has lower submit indices than any later
  barrier mark and a pool fsync syncs the whole volume, so it is durable no
  later than the successor's first synced entries (footer included).
  Pipelines are shared (`std::shared_ptr`) between the retiring and the
  active WAL for the wait.
- Barrier: the tail is written synchronously only when no block is in
  flight; with blocks in flight the stage fills to a full block within
  microseconds and rides the next submission. No constant introduced.
- Test `wal_pipeline_handoff` Part A: release with blocks in flight and
  concurrent retire; the released file (tail + footer) is complete once the
  shared pipeline drains, before its `Close()`; footer exactly at data end;
  one set of buffers ever. Part B: Database-level rotations under four
  writers, all retired, recovery of every key.

### Run 6: v1 hand-off (`axiom-raw-nvme2-5b-A1b.wal-handoff.SSxPGPXR`, launched 12:50:47Z)

Load 1597.03 s / 3.131M/s (run 3 1596.51, run 5 1625.23, SLOT 1690.35).
Below-2 GiB/s load time 109.8 s (run 3 125.3, run 5 168.1, SLOT 228.9). Two
level-3 generation births waited 1.5 s and 2.3 s (retries=0): both coincide
exactly with governor lookahead re-encodings of levels 4 and 5
(`trl-governor-action ... rela=1`, 982M and 1568M entries, 1.4-2.3 s under the
exclusive width freeze), which also block `flush.route`. Sum per load run:
run 6 6.8 s (17 actions), run 3 6.9 s, SLOT 8.2 s. Minor; not pursued.

#### Where the load time goes: attribution by concurrently active merges

The earlier "gap / producers / route drain" split classified by the latest
merge event and was polluted by overlapping merges: a small merge retiring
while a big one ran was counted as a gap. Counting active merges
(`merge.producers.begin` .. `merge-retire-delete`) and flagging producers
phases longer than 20 s (`states2.py`):

| Run | State | s | device rd+wr GiB/s | inserts M/s | flushed M rec/s |
|---|---|---:|---:|---:|---:|
| run 6 | big-merge producers | 673 | 5.94 | 0.96 | 0.93 |
| run 6 | one small merge active | 701 | 4.85 | 4.74 | 3.86 |
| run 6 | no merge (true gap) | 207 | 2.30 | 4.70 | 8.05 |
| run 3 | big-merge producers | 657 | 5.94 | 0.95 | 0.92 |
| run 3 | one small merge active | 707 | 4.79 | 4.64 | 3.82 |
| run 3 | no merge (true gap) | 213 | 2.29 | 4.90 | 7.85 |
| SLOT | big-merge producers | 639 | 6.01 | 0.71 | 0.65 |
| SLOT | one small merge active | 671 | 4.79 | 4.24 | 2.83 |
| SLOT | no merge (true gap) | 368 | 2.08 | 4.43 | 7.28 |

Reading: the big merges (42% of load) run the device at its ~6 GiB/s ceiling
with flush blocked and inserts paced to ~1M/s: byte-bound, unchanged by
changes 1-5. Everywhere else inserts sit at a writer-side ceiling of
4.6-4.9M/s regardless of whether flush is draining backlog (true gap, flush
8M rec/s, device 2.3 GiB/s) or falling behind (small merge, flush 3.9M rec/s,
device 4.85 GiB/s). In those 908 s the device has 20-60% headroom. The
process burns ~19-20 cores in those states; 16 writer threads at 100% would
be ~16 cores alone, so writers wait ~20-25% of the time (measured by passive
wchan sampling in gaps: ~10-12% nanosleep = ring full / pacer, ~10% futex).
Removing those waits is worth up to ~28% more inserts over 908 s (~200 s of
load if flush/merge absorb it; the small-merge state's device would rise to
~6 GiB/s). That is the target of change 5 v2 and of the set-switch futex
work after it. Governor re-encodings and route drain are second order.
