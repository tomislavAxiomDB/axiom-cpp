# Eager supersession during bottom merges — implementation-ready design (2026-08-04)

GOAL: remove old-generation routes as the merge's seal frontier advances, collapsing
merge-time ENTRY-BUFFER coexistence (~79% of the peak transient; measured peak 1,384 MB at
500M-linear -> projected ~950 MB). The dual skeletons (~290 MB at 500M) remain until
commit — author-accepted as "brief extra bitspace overhead."

## Why this is cheap and safe (assets already in the tree — all verified tonight)

1. **`TRLMap::RemoveRoutesByHashBatch(hashes, n, values)` EXISTS and runs in production**
   inside the merge's flip thread (compaction.cpp:493-495, dedup-collapse path). Batched,
   value-scoped, sorted-sweep. The TRLMap side of this feature needs ZERO new code.
2. **Hashes are free**: the flip pipeline already computes/carries every emitted key's hash
   (flip_buf, cut at kInlineFlipBatch, compaction.cpp:524-534). Retain instead of discard.
3. **Removal values are free**: `flip_input_numbers` already contains every input run's
   bucket number INCLUDING the consumed resident (resident_input_idx, :431). The removal
   value-set is exactly this vector.
4. **The publish pathway exists**: `on_output_registered` callback (compaction.h:39 block)
   is the database publishing output metadata. Per-seal publishing = a sibling callback
   with a metadata SNAPSHOT.
5. **Per-key insert-then-remove is proven safe** (2026-08-02 postmortem): removal is
   value-scoped, retires one interchangeable alias entry; "all inserts before any remove"
   was a do_flip-async artifact, not a semantic requirement.
6. **Crash safety inherited**: .trl replay resurrects some removed routes after a crash —
   benign (recency-ordered candidate probing; new route wins; transient extra fp).

## The ordering law (correctness cornerstone — do not weaken)

    SEAL (sstable fsync+close, compaction.cpp:748)
      -> PUBLISH (metadata snapshot through the seal frontier)
        -> REMOVE (old routes for flip batches wholly behind the frontier)

A read at any instant: key behind frontier -> new route + published fences + durable pages;
key ahead -> old route intact. Never zero routes. Removal after publish, always.

## Edit plan

### A. compaction.cpp — retain flip batches with frontier tags
- Where flip_buf is cut (do_flip, :473): if eager-supersede enabled, COPY the batch into
  `pending_removals` queue entry {hashes, partition_id, pages_at_cut = partition's
  total_pages_written at cut time}. Memory: ~8B/key, bounded by one sstable's key count
  per entry (~5 MB) x in-flight entries; freed as removals run. Per-cursor bound OK.
- P=2 NOTE: flip_buf receives hashes from BOTH partition emitters (:528-530 inserts from
  flip_hash_buf/seg_hash_buf per emitter). Tag at the EMITTER (each emitter knows its
  partition + local page count) — i.e., move the tagging up to where flip_hash_buf is
  filled, or keep per-partition pending queues and cut them independently of do_flip.
  DECISION: per-partition pending queues, cut at each partition's own seal.

### B. compaction.cpp — snapshot-publish at seal
- Seal site (:748, total_pages_written == 16384 branch, after fsync): assemble partial
  BucketMetadata from the accumulators that :1488 uses at the end (all_chunks,
  all_chunk_seps, all_sstable_ids, output_valid_pages) — COPY, don't move. The fence
  validator's short-sstable tolerance (c7027ac) already accepts the partial shapes.
- Invoke new callback `on_seal_publish(const BucketMetadata&)` (new param, default null).
- CAUTION: accumulators are per-partition or global? VERIFY at implementation: :1488 shows
  all_* names — trace their fill sites; under P=2 they may merge at join. If per-partition,
  snapshot per partition and publish the union; if global-with-locks, snapshot under that
  lock.

### C. compaction.cpp — lagged removal
- After on_seal_publish returns for partition p with sealed frontier F_p: drain that
  partition's pending queue entries with pages_at_cut <= F_p into
  `RemoveRoutesByHashBatch(batch, n, flip_input_numbers)` on the flip thread (serialize
  with inserts on that thread — ordering per batch is insert(new)-then-remove(old), the
  proven-safe order).

### D. database.cpp — pass on_seal_publish
- Mirror of the on_output_registered body: PublishBucketMetadataLocked(output_id, copy).
  Replacing the map entry under exclusive bucket_metadata_mutex_ is the existing pattern;
  readers hold shared and finish first.

### E. Flag + interactions
- `AXIOM_EAGER_SUPERSEDE=1`, default OFF, byte-identical unset.
- ResetLevelSlot at commit still runs (idempotent over already-removed routes; wipes the
  remainder + tables).
- dup-watch/estimator: old resident shrinks during merge -> dup UNDERestimated -> sizes
  LARGER -> safe direction. Note in gb-dup analysis.
- entries==disk-KV invariant: unchanged at rest (old disk runs retire at commit as today).
  Mid-merge, entries now DROP with the frontier — new observable, worth a diag line.

## Gates (non-negotiable — this is the silent-route-loss class)
1. build + `--test-batch-torture`
2. 20M FULL VERIFY (both sweeps missing 0, invariant exact, miss=0 throughout)
3. 100M full verify; then 500M-linear A/B: peak (clean, migd=0) expected 1,384 -> ~950 MB,
   settled/throughput unchanged. Watch fp trace for regression (removals shorten runs -> fp
   should DROP slightly during merges, not rise).
4. `miss=` is the only reliable early signal (v1 route-loss precedent). Monitor it live.

## REVISION 3 (2026-08-04 ~03:45 UTC) — two implementation discoveries, spec now complete

1. **Partition flip machinery is fully partition-local** (do_flip, flip_buf, flip thread all
   live in MergePartition scope) — pending-removal queues are naturally per-partition, no
   new cross-thread structure except the seal snapshot. SIMPLER than spec'd.
2. **Partition chunk page-indices are in the partition's ID space "until commit rebases
   them"** (PartitionOutput comment; assembly at compaction.cpp:1340-1400). The rebase is
   COMMIT-TIME knowledge: partition p's slot base = Σ prior partitions' FINAL sstable
   counts, unknowable mid-merge. Mid-merge snapshots in the final address space are
   IMPOSSIBLE. Correct alternative: **recompute the full union per seal** — snapshot both
   partitions' current (chunks, sstable_ids, valid_pages) under the seal mutex, rebase with
   CURRENT counts as bases (replicating :1370-1393 incl. boundary separators from
   first/last keys and non-final padding), publish atomically. Each snapshot is internally
   consistent at its instant (fences map page->POSITION in the snapshot's own id list);
   positions may shift between snapshots, which is fine because publish replaces the whole
   object atomically under bucket_metadata_mutex_. Cost: O(chunks-so-far) per seal (~32MB
   copy late in a 1B merge, ~60 seals — negligible vs the merge itself).
3. **Gate upgrade (MANDATORY):** a wrong rebase produces fences addressing wrong pages =
   silent read-misses that only surface AFTER removals fire — and it PASSES a 20M gate
   (single sstable per partition -> delta=0). The suite must include a 100M FULL VERIFY
   (multi-sstable partitions) before any scale run. 20M alone proves nothing here.
4. Read-path note verified: partial fences for not-yet-sealed keys resolve to a wrong-page
   probe -> key-absent -> next candidate (the FP-handling path; old route still present
   until removal, which lags seal). Wasted probe, never a wrong result. The existing
   pending_merge_inputs_ redirect covers pre-first-publish.
5. Removal execution decision: INLINE on the partition writer at seal, post-fsync (~650k
   hashes per seal ≈ small vs 8M flip batches); revisit a worker thread only if seal-stall
   shows in t_fsync/t_drain attribution.

## Predicted results at 500M-linear
- clean peak MB: 1,384 -> ~950 (buffers coexist only across the seal lag, ~1 sstable)
- worst clean bpe: unchanged ~10.7 (it's a tables transient, untouched)
- churn/load throughput: unchanged to slightly better (removal CPU lands in fold windows
  where admission is throttled and cores idle; sweep parallel by hash quadrant)
- SEGWORST/SEGPEAK: peak sample entries should stop reaching ~2.6x live keys
