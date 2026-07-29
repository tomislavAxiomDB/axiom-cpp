# Architecture v2: de-serializing the pipeline around the TRLMap

2026-07-28. Grounded in: three subsystem maps (write path, read path,
compaction/threads), a churn-phase cpu-clock profile (cpuhunt2), device truth
(devsample CSVs, D18), and the day's D17/D18 sweeps. The TRLMap's INTERNALS —
the packed data structure and how it buys its FPR at its bits/entry — are out
of scope by owner decision. Everything around it is in scope: who calls it,
when, on which thread, and what every other component does while waiting.

## The constraint, measured

At 100M keys / 8 writers / 8 readers, steady churn:

    device:      495-530 MB/s combined, 55-60% util  (ceiling ~740)
    CPU:         2.62-4.63 of 8 cores busy across profiled windows
    throughput:  ~500k ops/s churn

Neither resource is near saturation. The binding constraint is
SERIALIZATION: threads spending most of their time blocked or asleep.
The earlier "CPU-starved" reading (from a stale 7.5-core figure and the flat
scaling of the sweep insert) is RETRACTED; the flat insert scaling has a
different cause (below).

On-CPU pie at 4.63 cores (cpuhunt2, churn only, >=1%):

    12.45%  memcmp                (merge key compares + fence walks + read scans)
    11.31%  TRLMap::PutHashBatchSection   (insert path; internal, callers ours)
     6.43%  bench harness lambda
     6.70%  memmove variants      (arena, ring, page buffers)
     6.03%  kernel scheduler      (finish_task_switch + spin_unlock_irqrestore:
                                   the poll/sleep/wake churn made visible)
     3.63%  TRLMap::GetByHashInLevel      (probe path)
     3.12%  Memtable::Get         + 2.26% Database::Get
     3.00%  pthread_rwlock_unlock (shard locks)
     2.59%  Memtable::Put         + 1.53% WalRingEnqueue
     3.23%  SnapshotSorted sort   (flush-time)
     1.82%  flat_hash resize      1.60% SplitRepackWidenedChunk (governor)
     1.20%  introsort<u64>        (sweep's LoadRunTrlHashes)

## The blocking inventory (why <5 cores)

1. Every pipeline joint is a sleep-poll, not an event:
   flush workers poll the queue at 10ms; the tier-0 flush gate spins at 1ms;
   id allocation retries at 10ms; compaction workers poll at 50ms; the WAL
   drainer at 50us. Each handoff adds up to its poll interval of dead time,
   and the scheduler overhead of all this shows up as ~6% of on-CPU samples.
2. Every Put crosses ONE global mutex (active_set_mutex_), and set rotation
   runs INSIDE it — including a wal_mutex_ acquisition just to read the
   current WAL path (the historical 137.9ms stall, #60), ~144 rotations per
   60M-op churn.
3. Readers live blocked: no block cache, no fd cache — every 4KB page is
   open/lseek/read/close on O_DIRECT (4 syscalls), plus a posix_memalign per
   candidate, a zstd decompress per fence lookup (fresh DCtx each call), an
   ostringstream per page-path, a string-keyed std::map lookup and a linear
   registry scan under a global mutex per candidate.
4. The route-flip insert does not scale under load because of a parallelism
   COLLISION, not core scarcity: PutHashBatch internally splits big batches
   across slot-quarters on extra threads with a GLOBAL cap of 2 concurrent
   splits (kMaxParallelSplits); the sweep's outer 4-way range partitioning
   funnels into that cap and serializes. Two layers of partitioning, one
   semaphore.
5. One-merge-per-source-tier + deepest-first ordering lets the L0 merge (the
   only merge writers actually wait on) queue behind multi-GB deep merges on
   the 2 compaction threads: dead/paced windows measured at 10s against a
   2.5s L0 merge.
6. Writers sleep by design (the ramp) — correct, but the pace rate is fed by
   an EWMA of flush drain that goes stale-high when flushes stall.

## The plan (phases; each gated + full-verified + 100M A/B before the next)

Phase 1 — event-driven joints (small diffs, no data-path change):
  1a. flush_queue_: workers wait on a CV signaled by rotation's queue push
      (the CV already exists for writers; workers still poll).
  1b. tier-0 gate + AllocateForL0: CV signaled on id release (merge commit /
      RemoveRun), replacing the 1ms/10ms spins.
  1c. compaction workers: CV signaled on run-count transitions (flush publish,
      merge commit), 50ms poll retained as fallback only.
  1d. L0 PRIORITY: when tier 0 is at/over trigger, its merge goes first in
      the candidate order (today: deepest-occupancy-first unconditionally).
  Expected: handoff latency ~0, shorter paced stretches, scheduler share down.

Phase 2 — Put path de-serialization:
  2a. Pre-stage the next MemtableSet outside the mutex; rotation under the
      mutex becomes a pointer swap + queue push.
  2b. #60: WAL path for rotation pre-published outside wal_mutex_.
  2c. active_set_mutex_ -> atomic shared_ptr acquire/CAS (Put takes no global
      mutex; rotation is the only writer).

Phase 3 — read-path cost pack (#46 lite, before any block cache):
  3a. per-run fd cache (sharded, LRU, O_DIRECT fds) — kills 2 of 4 syscalls.
  3b. thread_local aligned 4KB read buffer — kills posix_memalign/free per probe.
  3c. thread_local cached ZSTD_DCtx + one-entry decompressed-chunk cache.
  3d. get_sstable_path via snprintf on a stack buffer.
  3e. bucket_metadata_ keyed by uint32 id (flat_hash_map) instead of
      std::map<std::string>; GetRunSeqRange from a by-id index instead of a
      linear scan under the allocator mutex.
  Then evaluate an actual block cache with the measured residual.

Phase 4 — compaction overlap and the insert collision:
  4a. RESOLVED WITHOUT CODE (2026-07-28): there is no collision. PutHashBatch
      already fans large batches out 4-way by slot quarter internally, and the
      sweep's outer range partitioning splits on the same quarter boundary
      (h>>62), so the two paths reach identical effective parallelism — which
      is why their times match. The inner cap's own comment records that
      raising fan-out 2->4 measured +0.5% (noise): the insert pass is
      bandwidth/bookkeeping-bound at ~3.7M keys/s, not thread-bound. More
      insert parallelism is a dead end on this hardware; the sweep levers that
      remain are 4b (overlap) and nothing else.
  4b. SHIPPED AS: inline INSERT during merge body + offline REMOVE.
      The body streams each 8M-hash batch of emitted keys into
      PutHashBatch(output) as it goes (no .trl read for inserts; the hashes
      are in memory at emit time), so by merge end every output route exists
      and the post-commit pass only REMOVES input routes. Kills ~60% of the
      flip tail and the double-route transient is bounded to the in-flight
      batch.
      HARD INVARIANT (ladder-caught, 2026-07-28): removes must NOT interleave
      with the body's inserts. Hash-driven removal is lookahead-lossy — a
      removed hash can take an ALIASED key's input route — so
      insert-before-remove holds per ALIAS CLASS, not per key: ALL inserts
      must land before ANY remove. The interleaved variant (insert+remove per
      8M batch) lost routes of not-yet-flipped aliased keys at ~3.7e-6/remove:
      259 unrecovered read misses in one 100M churn, the first correctness
      breach of the program. Do not retry with locks; the ordering is the fix.
      ENDGAME (separate proposal): value-exact purge — one chunk-scan repack
      dropping every entry whose value is in the input set. No hashes, no
      aliasing, no width freeze, no .trl; and because it is order-free wrt
      other values' inserts it can overlap the NEXT merge on a sweeper thread.
      New map operation, needs its own validation ladder.
  4c. MERGE BODY DE-WAIT (shipped with 4b follow-up). Wait-site timers on
      the body (printed per partition: "waits flip= acq= drain= fsync=
      trlseg= refill= sum=") showed the deep-merge body was 96% WAITS on
      three independent resources serialized on one thread: refill 4.0s,
      acquire 3.4s, flip 3.1s of an 11.3s loop, ~0.5s actual merge compute.
      Fixes: (1) merge output write unit 64KB -> 1MB with 8 async buffers
      (device: 331 MB/s @64KB vs 397 @1MB writes) -- acquire collapsed to
      ~0.1-0.2s; (2) the inline flip's PutHashBatch runs on an async worker,
      ONE batch in flight (memory bound 2x64MB/partition), failure joins as
      merge failure -- alias-class ordering unchanged (inserts still all
      precede the offline remove).
      MEASURED LIMITS (2026-07-28, do not re-litigate without new data):
      quartered 256KB concurrent sub-reads did NOT move refill (cursor is
      not qd-limited); deep-merge window runs 2.68/8 cores (not CPU-bound)
      at ~390 of ~610 MB/s drifted mixed ceiling (not bandwidth-bound).
      Device-limited floor for a 20M deep body is ~6.6s vs 10.5s actual.
      REMAINING (sized, unbuilt): prefetch RING (depth ~4) so input reads
      proceed during the merge's own write bursts, est. 2-3s/deep body; flip
      tail join ~2.7s bounded by one 8M batch. The single-pass K-way scan /
      loser tree idea is MOOT -- merge compute is ~0.5s.

  4d. SORTED CHUNK-ALIGNED SWEEP (author's insight: fold the insert into the
      merge's re-witnessing; the literal per-element form re-creates the old
      slow path — key order is not slot order — but the streaming spirit
      leads here). Hash order IS slot order for every bsp, so
      PutHashBatchDirect sorts the batch once (stable radix, in place, after
      the segment append) and cuts sections at CHUNK boundaries: each touched
      chunk is rebuilt exactly ONCE per call instead of once per 65k
      arrival-order section. The rebuild is O(occupied slots) per touched
      chunk regardless of items landed, so arrival-order sections paid ~550
      packed-entry copies per key at deep levels; the sorted sweep pays the
      ~11-copy floor for 8M flip batches and 4-10x less for flush batches.
      RCU guards get SHORTER (fewer chunks per section). The quarter fan-out
      becomes three binary searches over the sorted array (no copies).
      Within-slot stacking becomes hash order rather than arrival order for
      distinct same-slot hashes — candidate SET unchanged, probe order among
      same-slot aliases is the only observable. PutHashBatchSection is
      untouched. SMOKE (20M): deep-merge flipw 3.55-3.87s -> 0.36-0.46s
      (8-10x); bodies 10.5 -> 7.8s (deep), 7.2 -> 5.3s (t0); the body's
      residual wait is ~pure refill — the pump is pressed against the device.

  4e. SHIPPED 60303df (2026-07-29). VERDICT at 100M: churn 780.2k ops/s
      RECORD (+26% over 4d), load 1,007,100 puts/s RECORD (first >1M), fp
      FLAT 0.032-0.047 through every merge window (redirect deleted AND
      fresh generations inherit sibling geometry via ResizeEmptyLevel --
      without that, spares alias-stormed at ~90% negative fp per cycle),
      resets 0.0-0.26s typical / 4.3s worst under flush contention (was
      12-28s remove passes), at-rest memory 11.65/12.37 b/e (0.74 UNDER
      4d -- detached spares), anchors: 72,806 15th identical, misses 0/0.
      Two gate-caught SIGSEGVs (rebuild walking detached ranges; teardown
      stats walker) fixed with null-segment guards on every chunk walker.
      Reads now SKIP pending-merge-output candidates (inputs stay live
      until reset) -- pending_merge_inputs_ fan-out deleted.
      LEVEL PING-PONG RESET (author's design, 2026-07-29): route removal is
      abolished as a per-entry operation. Every merge consumes its ENTIRE
      source tier, so after commit every route in the source level slot is
      dead BY CONSTRUCTION — express that at level granularity.

      Structure: each tier owns TWO level slots. New runs (flush replenish or
      merge output) always land in the tier's ACCEPTING slot. When a merge of
      tier T starts, T's accepting pointer flips to the spare slot, so the
      merging slot receives nothing new; the merge's output value replenishes
      into the DESTINATION tier's accepting slot (next tier, or this tier's
      spare for the deepest-tier consolidation). At commit, the consumed slot
      is reset wholesale — per chunk under its lock: free the entry handle,
      clear the bitmap, zero counts — O(chunks), milliseconds; then its
      skeleton (chunk structs + bitmaps, ~10-20MB) is freed. Two merges of
      one tier cannot overlap (the tier must refill first), so one spare
      suffices.

      What this deletes: RemoveRoutesByHashBatch from the merge path, the
      alias-class hazard (the operation it constrained no longer exists), the
      steady-state .trl READ path (LoadRunTrlHashes at flip time), the flip
      buffers (64-128MB transients per merge), the width-freeze coupling, and
      the 12-28s remove tails. The merge body becomes pure scan+write; the
      inline insert (4d sorted sweep) is unchanged and now the only index
      work a merge does.

      Value -> slot routing: value ids are allocated sequentially within a
      tier's positional range; slot = the tier's generation parity at
      allocation, flipped when a merge of that tier starts. Replay
      reconstructs parity by replaying bucket creation in manifest order
      (same order as live). Fresh generations get fresh governor state and
      full-width replenish — no inherited-width debt (superior to the
      relabel/remap alternatives, which truncate lookaheads).

      Memory: at rest, ONE populated slot + ONE skeleton per tier — bits/entry
      unchanged, enforced by the bench RSS decomposition. Transient during a
      merge: the spare skeleton (~10-20MB) — net LOWER than the flip buffers
      it replaces. Double-routes during the merge window are unchanged from
      today (inputs + accumulating outputs both live through the body
      already).

      Reads: GetByHash probes per level slot; an active spare adds ~1 probe
      during merge windows, an empty freed skeleton costs a null check.

      Ordering at commit: publish output metadata -> reset consumed slot ->
      release input ids -> unlink files. The [publish, reset] window where
      stale routes point at retired buckets is the same window (much shorter)
      as today's [publish, remove-done]; existing bucket-metadata retention
      covers it.

      VALIDATION NOTE: the at-rest FPR count-identity lineage (72,806, 10
      consecutive runs) RETIRES with this change — terminal structure
      legitimately differs (fresh-width generations, no remove residue). The
      gate becomes: triple torture + bit-line + 20M full-verify with FPR
      within band (3.5-4.0% at rest) and zero misses + 100M A/B, plus the
      RSS decomposition proving the skeleton is transient.

      .trl endgame: after burn-in nothing reads .trl in steady state; keep
      writing them as the cold-start replay source (status quo), or drop
      them for a ~0.4x WA reduction at the cost of SSTable-scan rebuild at
      startup (~1 min at 100M) — author decision, separate change.

Phase 5 — pacing polish: clamp the observed_flush_bps EWMA staleness (decay
  toward the floor while flushes are gated) so paced windows track reality.

Phase ordering is by certainty x cost: 1 is nearly free and pure unblocking;
2 and 3 are localized; 4 carries the design risk (deferral bound, id
lifetimes) and goes last with the strictest validation. Correctness bar for
every phase: torture + 20M bit-line gate, one full-verification 20M churn,
structure identity (bits/entry, FPR counts) against the previous phase, then
the 100M A/B with device sampling.
