# Why the relational API costs more than the hand-managed workload

For measurements after the compact format and the remaining-cost investigation,
see [Remaining relational costs](relational_remaining_costs.md). The analysis
below describes the original format and remains historical evidence.

Investigation date: 2026-10-28. The user deferred FK positive-membership research
and requested this investigation. No production code or resource setting was
changed. Findings concern the original measured, pre-FK relational layer.

The regression is real and reproducible. The investigation identifies concrete
additional work in the relational layer: repeated serial reads, strict insertion checks,
eager row materialization, and a larger stored format. **The underlying native
transaction implementation did not change between the compared runs.** This is
not an isolated measurement of abstraction overhead: the new API also enforces
constraints that the old workload satisfied by construction.

## Accepted comparison and attribution limits

| Measurement | Hand-managed transactional KV | Relational API | Change |
|---|---:|---:|---:|
| Committed transactions/s | 62,494.75 | 47,685.92 | -23.70% |
| Load duration | 279.60 s | 765.44 s | 2.738x |
| Process CPU per committed transaction | 343.23 us | 489.25 us | +42.54% |
| Host device read bytes/commit | 30,595.85 | 37,271.59 | +21.82% |
| Host device write bytes/commit | 16,176.18 | 21,578.04 | +33.39% |
| Initial logical user key/value bytes | 150.43 GB | 190.51 GB | +26.64% |

Both use 999,561,142 initial entries, 1,922 warehouses, 16 loaders, 96 callers,
600 seconds of warmup and 1,800 seconds of measurement; the operation mix is
45/43/4/4/4. Both already use synchronous native transactions with WAL. Loading
has WAL enabled, nonsynchronous writes and a subsequent Flush. Allocator,
memory/cache budgets, workers, compaction, routing/FPR, raw storage and launch
environment match. The nominal 128-byte payload setting does not make the
encoded rows equally sized.

All 252 common files under native include/src/lib and the legacy workload
directory have identical archived content hashes. Native compile settings also
match; the accepted relational run used AXIOM_INSTRUMENT=0. Current unbuilt FK
and empty-range edits were deliberately excluded from this investigation.

A later relational run records 47,531.95 commits/s and 489.16 CPU us/commit,
closely reproducing the original result. This supports repeatability, without
turning two independent runs into a randomized causal experiment.

CPU includes background maintenance and failed attempts. CPU/device sample
differences span approximately 1,799 seconds, normalized by the full measurement
phase's committed rate. Device counters are host-wide and include compaction;
they are not isolated foreground I/O or NAND write amplification. The byte
model excludes engine framing and physical versions. Independent runs complete
different operation counts and end with different database populations.

## 1. Read-then-update repeats the read, decoding, and key validation

The business operation first calls GetForUpdate or MultiGetForUpdate and changes
the returned row. Relational Update then enters the generic Write path, which
unconditionally calls native GetForUpdate again, decodes the old row, extracts
its primary columns, re-encodes the primary key, and compares it with the key.
This also happens for tables without secondary indexes.

The native transaction caches pending writes, **not previous read results**.
Consequently the second read really re-enters the engine. It may hit memory or
cache; it is not necessarily another device read. It still incurs native key
encoding, dependency-set/map work, lookup and value copying, followed by the
second relational decode and primary-key check.

The extra reads are serial even where the business operation already used a
grouped read. For example, NewOrder batches its ten stock reads, then Update
performs ten individual stock rereads. Payment batches three reads, then makes
three individual rereads before checking its history insertion.

The following counts describe a complete successful business body with ten
lines per order and a full StockLevel window. They count keys passed to native
point/batch reads, excluding scans and internal commit validation.

| Operation | Hand-managed keys read | Relational keys read | Extra work |
|---|---:|---:|---|
| NewOrder | 22 | 45 | 11 rereads + 12 insertion absence checks |
| Payment | 3 | 7 | 3 rereads + 1 insertion absence check |
| OrderStatus | 12 | 12 | Same read count; different row/codec work |
| Delivery, nonempty | 13 | 26 | 12 rereads + selected queue-row existence check |
| StockLevel | 201 | 201 | Same point read count; different scan materialization |
| Mix weighted | 20.23 | 32.82 | +62.23% |

Counting a MultiGet as one API invocation, the weighted call count grows from
2.95 to 15.54: all 12.59 added calls are individual GetForUpdate calls. This
lengthens the dependency chain rather than adding independent batched work.
Neither driver retries failed attempts; counts above are not a retry estimate.

Native Commit deduplicates written keys against GetForUpdate dependencies.
Those extra reads do **not** double the commit validation set or logical writes.
Their immediate cost occurs before commit. Longer execution can also make a
snapshot older; whether this materially increases commit validation fallback
is unmeasured.

Source: sealed `src/relational.cpp:509-546,553-609`, `src/db.cpp:995-1020,1210-1227`,
`bench/relational/order_model.h:115-189` and unchanged
`bench/workloads/relational_operations.h`.

## 2. Strict insertion checks are real extra functionality

The old workload knows that its generated order, line, queue and history IDs
are new and issues Put. The reusable Insert API must reject an already existing
primary key, so it probes each row first. The original benchmark has one
nonunique secondary index and no FK checks; foreign keys or unique-secondary
index probes cannot explain this historical regression.

Commit's existing conflict validation only detects changes since the snapshot.
It cannot replace an absence check: a duplicate that existed before the
snapshot would pass that validation. Removing strict checks would weaken the
API and invalidate the comparison.

The smallest useful improvement is to batch independent strict checks using
the existing native MultiGetForUpdate path, while detecting duplicate keys
within the batch and preserving private writes and error behavior. A fused
commit predicate would require additional semantics and careful ownership;
it is not a free substitution for today's validation.

## 3. The typed format moves substantially more bytes

The legacy row value contains only non-primary numeric fields in a 128-byte
buffer. The relational value retains that padding while also storing the
primary columns, a row version/null bitmap and a bytes-field length. Its primary
key namespace adds nine bytes. The secondary-index key adds thirteen bytes and
its previously empty value acquires a one-byte row header.

| Logical entry | Old key + value | New key + value |
|---|---:|---:|
| Warehouse / Item | 143 B | 165 B |
| District / Stock | 152 B | 182 B |
| Customer / Order | 161 B | 199 B |
| OrderLine | 170 B | 217 B |
| NewOrder queue | 33 B | 68 B |
| Orders-by-customer index | 47 B | 61 B |

Across the initial population, this adds **40,076,518,884 logical bytes**,
or 26.64%. OrderLine alone is 576.6 million entries. Same logical write count
therefore does not mean the same WAL, memtable, page or compaction byte demand.
The measured increases in device work are consistent with this mechanism,
but their exact shares cannot be inferred by equating logical and physical bytes.

Storing primary columns once, reducing namespace overhead, and avoiding
unnecessary encode-buffer growth are distinct opportunities. Changing persisted
layout needs a versioned format/recovery compatibility plan; reducing the
application payload or changing benchmark padding would not be a valid fix.

Source: sealed `src/relational_codec.cpp:175-230`, `src/encoding.cpp:107-121`,
`bench/relational/order_model.h:19-50`, `bench/workloads/relational_model.h:38-57`.

## 4. Projection currently happens after full materialization

StockLevel requests only the item-ID column while scanning 200 order lines.
For each line, the cursor decodes every column, allocates the padding string,
builds a primary-key Row, re-encodes/verifies the key, then copies out the single
requested column. The old path also validates its payload, including padding,
but does not materialize typed primary columns or allocate a padding string.

Point reads and MultiGet similarly decode full `vector<variant<...>>` rows and
rebuild primary-key temporaries. ReadMany allocates arrays of encoded strings,
slices, byte vectors and family pointers before decoding output rows. Schema
lookup and touched-table tracking occur on each relational call. These are
concrete additional passes and allocations; their individual CPU shares have
not been isolated by a representative stack profile.

A schema-compiled projection decoder can validate structure while skipping
materialization of unused fields. Any implementation must retain malformed
encoding, primary-key mismatch and index-consistency checks. Reusing bounded
workspaces can then remove repeated temporary allocations without increasing
configured cache or memtable budgets.

Source: sealed `src/relational.cpp:240-245,280-332,585-609` and
`src/relational_codec.cpp:193-225`.

## 5. Loading uses a different algorithm

The hand-managed loader directly issues one native DB::Put per row/index entry.
The relational loader constructs typed rows and calls strict Insert inside
byte-bounded transactions, automatically maintaining the secondary index.
It performs **941,901,142 primary-row absence checks** and emits 57,660,000
automatic secondary entries. It also builds native private write/validation
sets and commits those batches. Larger encoded rows fit fewer entries in the
unchanged byte envelope.

Thus the 2.738x load duration is not simply the mixed-workload penalty repeated
over a billion entries. It adds checks and transaction bookkeeping absent from
the old loading algorithm, plus extra encoding and bytes. A constrained bulk
insertion path should preserve duplicate/index/atomicity guarantees and group
checks; it must not silently replace strict Insert with unchecked Put.

Source: sealed `bench/relational/order_engines.h:77-81,124-163`.

## Archived native counters support the work explanation

These counters cover warmup **and** measurement, normalized by 149,693,321 old
and 113,668,971 new committed transactions, unlike the measurement-only CPU table.

| Native counter per commit | Hand-managed | Relational |
|---|---:|---:|
| Single-Get routed fallthrough (`gets`) | 1.1253 | 12.4020 |
| Single-Get bucket probes | 1.1338 | 6.8150 |
| Single-Get false bucket probes | 0.00832 | 0.26237 |
| Single-point page requests (`get_device_ops`) | 0.7355 | 0.9547 |
| Noncached scan/MultiGet I/O waves (`scan_device_ops`) | 1.5248 | 1.6427 |
| Logical scan calls | 0.24083 | 0.24093 |

The `gets` counter increments after memory fast paths and includes absent keys
with no route; **11x routed attempts does not mean 11x disk reads**. These routing
counters do not inventory native MultiGet's routing work. Single-point page
requests increase 29.8%, while noncached scan/MultiGet I/O waves increase 7.7%.
A wave can contain multiple requests, and MultiGet shares that path with scans;
the second counter is not a scan-only device-request count. False probes can use
cached pages and are not a workload-independent FPR measurement. The routing
target remained unchanged. See sealed `src/database.cpp:4281,5442` and
`src/database_scan.cpp:939,2679-2699`.

Native commit still releases key ownership, snapshot state and family lock
before waiting for WAL durability. The relational schema gate is held shared;
without concurrent DDL it does not serialize commits as an exclusive lock would.
Existing counters do not isolate ownership waits, commit-validation fallback,
WAL waits or runnable scheduling delays. The higher CPU cost alone does not
establish CPU saturation or exclude these secondary effects.

## Dynamic boundary and allocation verification

A new instrumented run used the **unchanged archived correctness fixture**:
two warehouses, two districts, five lines/order, forty items, 846 initial
entries, two loaders and 1,000 deterministic sequential operations. It uses
directory storage and the established small fixture resources; it is not a
representative performance run. Both adapters execute in the same binary with
the hash-verified native library from the accepted hand-managed run and freshly
compiled, sealed pre-FK relational sources.

All 1,000 paired outcomes matched, including explicit rollbacks every thirteenth
operation. Initial and final contents of all nine tables matched, and both
business-invariant validators passed. The boundary counters exactly confirmed
the formulas at this fixture's five-line size:

| Operation | Native keys read, old/new | Caller allocations/operation, old/new | Requested allocation bytes/operation, old/new |
|---|---:|---:|---:|
| NewOrder | 12 / 25 | 219.0 / 477.5 | 22,966.8 / 51,216.5 |
| Payment | 3 / 7 | 76.1 / 147.9 | 6,048.9 / 13,699.2 |
| OrderStatus | 7 / 7 | 106.0 / 160.0 | 9,244.8 / 16,500.8 |
| Delivery | 8 / 16 | 190.7 / 404.3 | 25,143.9 / 47,338.0 |
| StockLevel | 41 / 41 | 409.2 / 1,234.9 | 79,662.8 / 197,583.1 |

The loader issued 846 direct native Put calls on the old path, versus 766
absence checks and 846 transactional Put calls on the relational path. Native
write counts matched for every business-operation type. This establishes extra
read/allocation work with equal business results; it does not measure a
production throughput penalty for each mechanism.

Allocation counts cover `operator new/new[]` requests on the thread executing
the business operation, including native foreground work and commit/rollback.
They exclude background threads, direct malloc calls and loader allocations;
requested bytes are cumulative allocation traffic, not retained memory or RSS.
Point-returned byte counters exclude iterator-scan payloads and physical I/O.
Instrumentation changes execution overhead, so no fixture timing is reported.

The run completed successfully as
`axiom-api-cost-fixture-20261028-r2.service`, invocation
`746ac69269b6481d91992afa4758c3d7`. Evidence, build commands, exact effective
settings, wrapped symbols and PID/start-tick identities are under
`/mnt/ebs-archive/axiom-relational-api-cost.20261028/fixture-r2/`.
An earlier diagnostic build failed on a local type-name collision; it opened
no database. Its packet is retained as `fixture-r1`.

## Fix priorities and verification requirements

1. **Reuse transaction-owned, already checked row images for Update.** This can
   remove the redundant native read, decode and key verification together.
   Retain exact snapshot/table-generation identity; preserve update tracking,
   private writes, savepoint rollback, delete/reinsert and index before-images.
   A caller-supplied old row is not sufficient proof. Bound retained state by
   the transaction working set; do not introduce an unbounded row cache.
2. **Batch independent strict insertion checks**, particularly NewOrder and
   initial loading. Preserve immediate error/poison semantics, duplicate
   detection within a batch, unique-index ownership and rollback.
3. **Decode projections without constructing unused fields**, then reuse
   bounded encoding/batch workspaces. Preserve corruption checks.
4. **Compact the stored format** as a separately versioned change, preserving
   the full application payload and restart/recovery compatibility.

The first remedy targets 6.72 redundant point-read keys per mix-weighted complete
operation: 11 for NewOrder, three for Payment and 12 for Delivery, weighted by
their frequencies. That is 53.4% of the 12.59 extra requests, before addressing
Insert checks or cursor reuse. It would also remove repeated decoding and
temporary construction. This is a work-count opportunity, **not a predicted
throughput improvement**. After those rereads are removed, batching NewOrder's
twelve independent insert checks could shorten its native read-call sequence
from sixteen calls to five, versus the old four, while still checking all keys.

NewOrder's mean latency increases from 1,493.49 to 2,127.98 us. At the configured
mix it contributes 60.0% of the weighted additional mean latency; Payment adds
21.0%, StockLevel 11.7%, Delivery 5.6%, OrderStatus 1.7%. These are prioritization
weights, not an attribution of CPU cycles to individual implementation choices.

Any eventual optimization needs focused correctness/recovery tests and the
unchanged representative workload, including CPU, I/O, throughput, tails,
memory, cleanup and restart costs. No recovered throughput is claimed here.

## Reproduction and evidence

- Archive analyzer: `bench/relational/analyze_api_cost.py`.
- Evidence: `/mnt/ebs-archive/axiom-relational-api-cost.20261028/archive-analysis.json`.
- Native call-chain and invariant review:
  `/mnt/ebs-archive/axiom-relational-api-cost.20261028/native-path-findings.md`.
- Dynamic boundary/allocation fixture: `bench/relational/api_cost_diagnostic.cpp`
  and `bench/relational/run_api_cost_diagnostic.py`.
- Decision/lifecycle record:
  `bench/checkpoints/20261028-relational-api-cost/DECISION.md`.

The analyzer verifies archived source and binary hashes, profile/environment
equality and resource sample identities. Its JSON retains inputs and sampling
boundaries. The fixture uses the recorded small correctness configuration and
the hash-verified historical native library, compiling only the sealed original
relational sources and diagnostic harness. Fixture timings are not performance
results. Current production source and configuration remain unchanged.
