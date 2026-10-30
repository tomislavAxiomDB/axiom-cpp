# Compact relational storage format

New tables store primary-key fields once, in the key. Their values contain only
non-primary columns, using a layout compiled once from the immutable schema.
Existing tables retain their original encoding. Engine memory, worker, cache,
compaction, allocator, durability and storage settings are unchanged.

## Representation

Storage format 2 uses a one-byte record kind and ordered, length-prefixed uint64
table/index identifiers. Small table prefixes occupy three bytes; small index
prefixes occupy five. The existing ordered tuple codec and its range semantics
remain unchanged.

Nonempty values have a version byte and bits only for nullable stored columns.
Fixed-width columns use their schema widths. A final variable-width column uses
the remaining record bytes; other variable columns retain explicit lengths.
An empty layout has an empty value. Unique indexes retain the primary-key owner
suffix, omitting its length when there are no included fields. Arbitrary bytes,
NULL versus empty values, canonical numeric encodings and UTF-8 validation
remain enforced.

Encoding writes directly from the full typed row into one exactly reserved
buffer. It avoids copying a selected row first. Reads reconstruct primary fields
from the requested key or the cursor key instead of decoding duplicate fields
from the value and re-encoding them for comparison.

The order-workload application payload remains unchanged. Its initial logical
key-plus-value sizes, excluding native family/page/WAL framing, are:

| Entry | Hand-managed | Original relational | Compact relational |
|---|---:|---:|---:|
| Warehouse / Item | 143 B | 165 B | 141 B |
| District / Stock | 152 B | 182 B | 150 B |
| Customer / Order | 161 B | 199 B | 159 B |
| OrderLine | 170 B | 217 B | 168 B |
| NewOrder queue | 33 B | 68 B | 31 B |
| Orders-by-customer index | 47 B | 61 B | 43 B |

For the established 999,561,142-entry population, the calculated logical total
falls from 190,509,735,170 to 148,318,774,002 bytes: 22.15% smaller. This is codec
accounting, not a measured physical-storage or throughput result. The loader
derives its charges from the actual codec while preserving its existing byte
budget, loader count and application data.

## Compatibility and correctness

Catalog version 3 records each table's immutable storage format and prevents
older binaries from opening compact or mixed-format catalogs. Version 2 was
already reserved for the pending foreign-key feature. Existing format-1 tables
remain readable and writable; adding indexes does not silently migrate them.
Garbage records retain the format needed to reclaim the correct namespace.

Tests cover exact persisted sizes, empty values, NULLs, composite and nonleading
primary keys, numeric extremes, embedded zero bytes, a 65,537-byte value, malformed
encoding, unique/covering/noncovering indexes, savepoints, concurrent conflicts,
index backfill/recovery/drop, and mixed-format reopening and reclamation.

Two native scan defects surfaced during qualification and blocked rollout:

* A scan only honored the initial completed compaction interval. After resuming
  sources, a later completed interval could expose an obsolete source record
  whose tombstone had been collected. The failure also reproduced with legacy
  rows. Scans now retain all exact coverage intervals with their immutable
  output owner and skip obsolete source ranges in either direction. Normal
  publication shares existing range arrays; no per-record structure is added.
  The deterministic regression returned 31 rows instead of 30 before the fix.
* A checksum failure in speculative read-ahead discarded earlier verified
  records. Page reads now expose only their verified prefix. An iterator can
  return completed records and reports Corruption on reaching the bad page.
  A plain scan still rejects and clears a request containing damaged data.
  Healthy reads add no I/O or checksum pass, and damaged pages never enter the
  cache. Existing page-corruption and iterator-boundary tests cover this path.

Two boundary fixtures still calculated record sizes for pages without checksum
trailers. They now derive exact-fit values from the checksummed page payload.
Their I/O-count requirements remain in force.

## Validation and performance status

ASan/UBSan relational, transaction, snapshot, scan and page-corruption groups
passed. Repeated compact and legacy mutation checks, clean Release qualification,
shared-operation comparisons and the unchanged full-size benchmark are tracked
under `/mnt/ebs-archive/axiom-relational-compact.20261029`.

The representative binary uses the same standalone benchmark CMake entry point
and compiler flags as the accepted original relational run. Root Release tests
are built separately. A directory initially named `build-release` was reused by
the first sanitizer script; it is sanitizer-only and is never a benchmark input.
Failed attempts and diagnostic receipts remain available.

The full representative run finished PASS on 2026-10-29 at 03:54:46 UTC, including
initial, updated and reopened validation. All 31,270 pre-existing catalog nodes
are unchanged; device permissions were restored. The service exited successfully.

| Metric | Original relational | Compact | Change |
|---|---:|---:|---:|
| Load | 765.44 s | 646.29 s | -15.57% |
| Measured commits/s | 47,685.92 | 51,318.01 | +7.62% |
| Mean committed latency | 2.010 ms | 1.867 ms | -7.08% |
| p99 histogram upper bound | 10.748 ms | 8.913 ms | -17.07% |
| Peak process RSS, including reopen | 5.145 GiB | 4.766 GiB | -7.38% |
| Process CPU per commit | 489.25 us | 471.09 us | -3.71% |
| Device read bytes per commit | 37,271.59 | 31,106.81 | -16.54% |
| Device write bytes per commit | 21,578.04 | 16,358.71 | -24.19% |

The 1,800-second measured phase completed 92,372,694 commits. A second accepted
old relational control recorded 47,531.95/s. The candidate remains 17.88% below
the hand-managed 62,494.75/s. This is an aggregate improvement, not a claim that
every metric improved or that independent runs isolate the compact codec alone;
the candidate also contains the two native correctness fixes described above.

Retain the adverse observations: the maximum transaction latency rose from
140.61 to 200.13 ms; OrderStatus mean latency rose 1.20%, although its p95/p99
improved. Final close rose from 0.65 to 9.01 seconds. The shutdown log records
one active compaction and 8.36 seconds waiting for completion, including 7.91
seconds retiring its source files. No I/O errors or retained workspaces remained.
Reopen was 64.28 versus 66.49 seconds. Total native lifecycle was 3,170 versus
3,280 seconds, including all cleanup and reopening, with more committed work.

At mixed-workload end, routing occupied 2,143,470,624 bytes / 9.148 bits per
physical route entry, versus 1,988,820,208 / 8.912 previously, excluding fences.
The physical route population was 4.99% larger. False candidates per commit
over warm-up plus measurement were 0.2690 versus 0.2624; this is not an
absent-query FPR measurement. The configured FPR target remains 5%.

After final close, the new raw namespace allocated 310,099,574,784 bytes versus
444,818,522,112 previously. Accounting excludes retained databases and includes
data, routing, metadata, WAL and allocation-unit slack. Different completed
write counts and compaction states make this an observed footprint, not a
same-state compression ratio. The independently calculated initial logical
representation reduction remains 22.15%.

Reproducible analysis, sampling boundaries, all four controls/candidates and
input hashes: `/mnt/ebs-archive/axiom-relational-compact.20261029/comparison-analysis.json`.
Its adjacent `analyze_compact.py` reuses the frozen archive analyzer, verifies
retained catalog entries and accounts for each newly allocated raw extent.

Transaction-owned read reuse and batching of strict insertion checks remain
separate, unresolved opportunities. Pre-existing foreign-key changes are
preserved; this workload defines no foreign-key constraints and does not qualify
that deferred feature. No commit or push is part of this change.
