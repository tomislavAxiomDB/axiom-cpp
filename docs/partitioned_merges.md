# Partitioned merges — design (saturation program leg 1)

Goal: a single merge's throughput is one thread's k-way merge (~20MB/s
output measured). Partition each merge's key range so P workers merge
disjoint subranges concurrently into ONE output run. Target: ~P x merge
throughput; on this box (4 compaction workers) aggregate output moves
toward the disk instead of one core.

Constraint (author charter): the TRLMap and fences must not change in any
meaningful way. This design is theory-neutral: the output remains exactly
one sorted run — one bucket id, one seq range, per-sstable fences, chunks,
and .trl segments precisely as an unpartitioned merge would produce.

## Mechanism

1. SPLITTERS: the largest input run's sstable boundaries are natural,
   pre-balanced splitters (sstables are key-ordered within a run, ~64MB
   each). Choose P-1 boundary keys from it (first key of selected
   sstables, read from the sstable's first page header — one page read
   per candidate).

2. READERS: no Seek needed. Each partition opens, per input run, a
   SortedRunReader over only the CONTIGUOUS SUBSET of that run's sstables
   intersecting the partition's range (per-sstable first keys locate the
   subset), then Next()s past records below the partition's lower bound
   inside the first sstable (bounded by one sstable's worth of skipping).
   Each partition stops at its upper bound.

3. OUTPUT IDS — the load-bearing trick: bmeta chunk entries encode
   ABSOLUTE page indices as sstable_id*16384 + page, so sstables cannot be
   renamed/renumbered after writing. Instead, pre-assign each partition a
   fixed id BLOCK: partition p starts at id p*B, where B is sized from the
   partition's input bytes plus slack. Id gaps between partitions are
   legal: run discovery sorts by id and requires only that id order ==
   key order, which block assignment guarantees (all of partition p's ids
   precede partition p+1's, as do its keys). Every sstable computes its
   absolute page indices from its final id at write time — no renaming,
   no renumbering, no metadata rewriting. A partition overflowing its
   block aborts the merge loudly (retry unpartitioned; sizing slack makes
   this rare).

4. METADATA COMMIT: each partition accumulates its own vpmeta/bmeta/
   csmeta bytes and .trl segments (all per-sstable structures). Commit
   concatenates them in partition order (= id order = key order), then
   registers the run once, exactly as today. RegisterCompactedRun,
   metadata publish, route-flip sweep (parallelizable per partition,
   same two-pass insert-before-remove), input deletion — ordering
   unchanged from the deferred-flip design.

5. CONCURRENCY SEMANTICS: one merge, one in_flight claim, one commit —
   the partition workers are internal to CompactRuns. Backpressure,
   quiescence, and scheduling see a single (faster) merge.

## What could break, and the gates that would catch it
- Id-block overflow (loud abort + fallback, tested by forcing tiny B).
- Boundary duplicates: a key equal to a splitter must land in exactly one
  partition (lower-inclusive/upper-exclusive, enforced in both the reader
  subset choice and the stop condition).
- Dedup across partitions is impossible BY CONSTRUCTION (disjoint ranges),
  so second-run-wins semantics stay per-partition-local, identical to
  today within any range.
- Full gauntlet (entries==disk-KVs, at-rest FPR bit-identity, zero misses)
  plus a forced-multi-sstable-partition run and a splitter-on-duplicate
  test case.
