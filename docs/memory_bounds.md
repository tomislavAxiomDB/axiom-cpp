# Memory bounds: measured profile, mechanisms, and staged work

## Write performance vs RocksDB (2026-07-21, after the write-path work)

Single writer, matched workload (24B key, value U[16,128], WAL on), RocksDB
out-of-box leveled + 10-bit bloom, same box (4 compaction + 2 flush threads
ours; rocks defaults):

  scale   AXIOM               ROCKS               margin
  5M      25.7s  (195k/s)     ~30s  (~165k/s)     +18%
  20M     103.3s (194k/s)     116.2s (172k/s)     +12%
  50M     231.6s (216k/s)     276.7s (181k/s)     +19.5%
  100M    509.9s (196k/s)     558.0s (179k/s)     +9.4%

Post-trim whole-DB at the same scales: axiom 18.5/15.6/15.4 b/k vs rocks
14.1/14.4/14.0 (axiom index 11.5-11.7 vs rocks 13.7-13.8). Churn writes
124-136k/s under 8 concurrent readers. Device at ~38% utilization during
load (53 MB/s writes + 22 MB/s reads vs ~400 MB/s NVMe): the single writer
core is the binding constraint — concurrent writers are the staged next 3-4x.

What bought it (all correctness-gated by the full-verify gauntlet: post-load
sweep, at-rest sweep, TRLMap empty-check, chunk-structure sweep, and the
entries==disk-KVs invariant, now a hard FAIL):
- Memtable: single flat map over a bump arena (was dual btree+hash of vector
  copies; ~41% of cycles) -> +45% single-writer.
- TRLMap batched flush insert (PutHashBatch): one decode-merge-encode pass
  per touched chunk per SST segment (was per-key ShiftBits tail shifts, ~20%
  of cycles and the flush bottleneck) -> flush keeps pace, no throttling.
- Write backpressure: bounds memory without costing wall-clock (work is
  conserved; performed at the paced rate instead of deferred into RAM).

Objective (design contract): memory is minimized at all times. Any overhead
must be O(fixed) or O(log N) — never O(N) — and its relative share must go to
zero as the dataset grows. At high volume the TRLMap routing structure IS the
footprint; everything else amortizes.

## Measured profile (v4 sweep, 24B key / value U[16,128], 10% churn,
## MALLOC_ARENA_MAX=2, governor settled, ghosts verified 0 at every scale)

  scale   routing (pure index)    post-trim whole-DB    non-routing gap
  5M      10.42 b/k (6.8 MB)      46.8 b/k (30.7 MB)    ~24 MB
  20M     10.95 b/k (28.7 MB)     24.3 b/k (63.7 MB)    ~35 MB
  50M     11.51 b/k (75.5 MB)     17.6 b/k (115.6 MB)   ~40 MB
  100M    11.74 b/k (154.1 MB)    15.5 b/k (203.2 MB)   ~49 MB

  Routing = entry buffers + chunk tables + chunk locks + fences (TRLMap-
  internal state only; memtable/threads/allocator excluded by construction).
  Routing grows ~1 bit/key per decade (K = ceil(log2(N/p))). The absolute
  non-routing gap grows sub-linearly (10x keys ~= 2x gap): Rinne pool
  per-size-class window slabs (committed, mostly untouched; ghosts zero at
  all scales — the online compactor retains nothing), memtable, thread
  stacks, irreducible allocator residue. 1B extrapolation: ~13 b/k ~= 1.6 GB
  real resident.

  Reference: RocksDB (out-of-box leveled, 10-bit bloom, same workload &
  measurement) is flat ~14 b/k at all scales = its index+filter (13.7).

## Mechanisms

### Write backpressure (RocksDB slowdown/stop pattern)
Measured failure: a 100M load outran flush/compaction and silently queued
~22 GB of memtables (VmRSS 28.4 GB on an 11 GB dataset); ForceFlush then
blocked ~19 min repaying the debt. Writes must never defer pipeline work
into unbounded RAM.

Bound: flush backlog counted in queued MemtableSets (each up to
num_memtables x max_memtable_size).
- backlog >= flush_backlog_slowdown_sets (default 2): each Put is paced to
  delayed_write_bytes_per_sec (default 32 MB/s) via a lock-free token
  bucket — writers reserve slots on an atomic pacing clock (fetch_add of
  the write's cost; clock clamped forward on idle so stale credit cannot
  fund a burst).
- backlog >= flush_backlog_stop_sets (default 4): Put blocks on a condvar
  until a flush worker drains below (released on shutdown).
Both checks run at Put entry holding no locks; fast path = one relaxed
atomic load. Worst-case queued memory = stop_sets x set bytes (default
4 x 256 MB = 1 GB with 4 x 64 MB sets).

Validated at 20M: RSS flattened at ~3.8-4.0 GB (vs unbounded growth
before); load rate visibly stepped 115k -> 60k -> 32k puts/s as the
throttle matched the true pipeline rate.

### Migration memory (verified incremental for data)
RebuildLayoutForConfigs migrates chunk-by-chunk (Phase B): a repack
allocates the child chunk's entries buffer exact-size, migrates, flips
old_chunk_valid under the chunk lock, and frees the parent's buffer
immediately; unmodified chunks transfer their Rinne handles (no alloc, no
copy). Peak in-flight ENTRIES overhead is one parent + children
(~100s of KB) independent of level size — there is no
copy-everything-then-free anywhere in the data path.

The remaining transient is metadata only, allocated up front in Phase A:
staging chunk table (~64-137 B/chunk including the embedded occupancy
bitmap), staging lock bitmap (1 B/chunk), old_chunk_valid (1 B/old chunk).
Old tables freed promptly in Phase C after one RCU grace period. Transient
~= 2.0 b/k for the migration's duration: ~26 MB @100M, ~260 MB @1B.

Stable-bottom capacity growth uses the same bound without a serialized
whole-level sweep. Preparation allocates the disjoint successor chunk table and
the existing one-byte parent-authority array, but copies zero entries. The first
width-frozen compaction batch that touches an old parent locks it, splits its
packed stream into the two successor children, release-flips authority, and
immediately frees the parent payload. Readers that observed old authority wait
on that same parent lock and recheck; no second state array or per-entry tag is
needed. Completion splits only untouched tail parents and promotes the already
ordered successor table directly -- there is no right-hand-side table to merge
and no second population copy. Thus resident entry payload remains one logical
population modulo one parent split in flight; only the explicitly-accounted
migration metadata overlaps. Durable `.trl` witnesses remain persistence-only
and are not consulted by the live widening algorithm.

### Staged: segmented chunk table (toward theoretical cost)
Split the global Chunk array into fixed segments behind a small always-hot
directory (segments[idx >> S][idx & mask]). Unmodified levels' segments are
shared between snapshots (no copy). Sharper: because the per-chunk flip
happens under the chunk lock (readers lock -> recheck valid -> route to
staging), an old segment whose chunks have all flipped is unreachable — its
structs are freeable incrementally as the migration loop passes, without
waiting for the grace period (only the 1 B/chunk lock/valid arrays need
it). This makes the table transient O(segments in flight), matching the
entries. Cost: one extra dependent load per table access from a
directory that is a few KB even at 1B (~L1 hit; <1% on Get). Risk: touches
the dual-snapshot ownership logic (per-segment ownership across
snap2/snap3 and the abort path) — requires author review of the
reader-safety argument before implementation.

### Allocator shedding (pending)
Freed churn memory parks in glibc free bins until trimmed (the 22 GB
transient was fully returnable; post-trim delta was 0.19 GB).
MALLOC_ARENA_MAX=2 makes trim effective but nothing calls it continuously.
Plan: periodic/idle malloc_trim inside the DB (or jemalloc with decay) so
raw RSS tracks the post-trim curve in production. The Rinne pool needs no
trim by design — the online compactor keeps ghosts at zero (verified).
