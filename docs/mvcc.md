# Visibility and version retention

## Snapshot point-read component, 2026-10-06

`Snapshot s = db.GetSnapshot()` returns a copyable RAII registration with an
exclusive `read_before()` bound. `ReadOptions{s}` retains that registration.
`ReleaseSnapshot(s)` clears that handle; other copies keep their boundary live.
`Get` and `GetWithSeq` accept these options and reject a handle from a different
Database. Handle destruction remains safe after Database destruction, though
reads require the original Database to remain alive. `axiom.num-snapshots`
counts registrations, not copies. Snapshot creation rejects legacy output mode
and shutdown. Ordinary point-write acknowledgements still finish independently.

Flush and compaction capture the registry after owning their sealed inputs.
They retain the newest record and each reader-visible version, with one route
per distinct key. Compaction publication excludes its currently unfinished
version group, including groups crossing SST boundaries. History flags and
physical ownership travel with every partial/final metadata image. Range
coverage and bottom reclamation respect the oldest reader/unfinished-writer
bound. Point reads filter both point records and range markers; skipping an
oversized newer value needs only its final payload page to locate the next
version. Empty, long and page-spanning keys remain supported.

Gate67 passed serial/2/4-lane history flush and crash metadata boundaries
(10/10). Gate68 passed selective compaction history and physical reclamation
after release (6/6). Gate69 passed the Database snapshot model, concurrent batch
visibility, lifetime/copy/foreign-handle checks, allocation-failure record-log
cleanup and ordinary Get/Delete regressions (9/9, 25.44s). These are functional
results; snapshot performance is unmeasured. Snapshot Scan passed gate71 (5/5).
Forward/reverse iterators passed gate72 (4/4): model walks, direction changes,
owned bounds, prefixes, idle readers across flush/compaction, and history groups
crossing SSTs. MultiGet passed gate73 (6/6) against the same retained-version
model and concurrent cross-chunk batch reads. Historical design/status notes below
are superseded where they conflict with this component status.

`NewIterator(ReadOptions)` captures an implicit snapshot when none is supplied.
It copies bounds, and owns at most a 16 KiB result window plus one oversized
record. A refill acquires current source leases, merges at the retained sequence
boundary, then releases those leases before returning. Thus an idle iterator
does not pin memtables or block their flush. Reverse cursors decode a page's
record-start offsets forward, select key groups backward, then select the first
visible descending-sequence version. Offsets cover one page per run cursor.
`Seek`/`SeekForPrev` set the complete target as the optional prefix;
`SeekToFirst`/`SeekToLast` clear it. Typed Scan uses this iterator and preserves
the frozen ScanBuffer API; legacy output mode keeps its compatibility scan.

MultiGet acquires one snapshot for the whole call and processes at most 64
input keys at once. A TRL batch shares one RCU layout view; candidate resolution
is shared with Get, with physical leases captured before releasing the resolver
lock. One candidate per key is selected per wave, sorted by run/page and
deduplicated before io_uring submission. Value/history continuation reads reuse
the bounded cursor slabs. The fixture proves 64 requests to one page issue one
page in one wave, and 128-key calls see one atomic batch version during writes.
These properties establish actual batching and visibility, not a throughput
improvement. Older deferred features/performance notes below are historical.

## Snapshot boundary and bounded memtable history (M4 components)

Snapshot creation now has a separate zero-length publication fence. It waits
for reservations below its exclusive sequence bound, while later reservations
pause before storing records. The Database integration must acquire its batch
mutex before this fence, and must not hold active-set/queue locks while waiting
for older writers. Registration occurs before releasing the fence. Ordinary
Put/Delete acknowledgements remain independent of earlier unfinished writes.

The retention registry collects snapshot bounds and CompletedBefore under one
mutex. A capture missing a newly registered bound S either preceded its fence
or still observes that fence's reservation at S, so its completed bound cannot
exceed S. Nodes and plans are explicitly heap-accounted, proportional to live
readers. Copied handles share one registration and release safely on any thread.

At the first snapshot boundary touching an active memtable, current heads are
marked in place using bit 63 of the packed in-memory sequence/type word. The
bit is atomically accessed, masked by both sequence and type decoding, never
serialized, and leaves each record at 32 bytes. There is no side map. That
initial candidate count is exactly the existing one-pointer-per-live-key sort
allowance. Each later admitted record adds one pointer to the candidate charge
within the same resident limit. Flush sorts only those initial heads plus the
later record-log suffix, then applies its immutable retention plan.

No-snapshot tables keep the head-only path. A bounded sealed table with no live
snapshot cutting its sequence envelope also needs only heads: a future snapshot
fences after these installed records. Unfinished older reservations still
prevent unsafe tombstone GC, independently of retaining overwritten records
that no read can observe. A requested older snapshot without the necessary
initial protection is rejected rather than silently losing history. History
point reads reuse an already available ordered index; absent one, bounded
tables scan their resident log without allocating an unfunded index.

Tests-60 passed snapshot fencing/registry concurrency and failure cleanup.
Tests-61 passed the new 512 KiB history model, memtable layout/budget, batch
flush, delete and prior registry tests (8/9). The legacy empty-key fixture in
the remaining flush-writer test was obsolete: v1 cannot distinguish it from
padding. Tests-62 passed its revised legacy-rejection/v2 round-trip oracle,
including masking the in-memory history bit from the persisted tag. Database
snapshot APIs and multi-version flush/compaction integration remain unfinished.

Working design and requirements, updated 2026-10-06. M3 atomic batches have an
initial prototype with functional qualification; M4 snapshots remain unimplemented. The original
global completed-prefix prototype below was
rejected on performance evidence. The author authorized continuous M3-M8 work.

A write program owns a contiguous sequence range. Its reservation remains live
until every operation is installed. A write acknowledgement must not precede
visibility of its final operation. A batch must appear atomically to readers.
Exclusive read bounds also represent an empty database without inventing a
negative sequence. WAL batch framing/replay and
sync acknowledgement remain separate, deferred M1 obligations; unsupported log
modes must return NotSupported before installing anything.

The per-writer reservation domain protects point-tombstone GC from delayed
writers. A finishing reservation clears only its own slot. Ordinary Put/Delete
acknowledgements do not wait for unrelated writers. Slot storage is bounded by
concurrent writers. Reclamation scans the registry; ordinary completion does not.

The rejected prototype cached a monotonic completed prefix and made all writes
wait for earlier unfinished reservations. Its out-of-order path scanned slots
under a mutex and broadcast a shared condition variable. A 5B candidate load
dropped to about 1.65M/s; a bounded CPU profile attributed 33.59% of sampled
process CPU to futex work on those two mutexes. Get/Scan did not yet consume
that prefix. The barrier has been removed and the corrected source qualified;
see `bench/checkpoints/20261005-semantics-visibility/DECISION.md`. These results
reject this implementation, not the required atomic-read semantics. Settle and
measure the replacement before enabling batches or snapshots.

Reader registration must announce before choosing a
boundary, then publish that boundary before accessing versions. Flush and
compaction collect reader boundaries plus the unfinished-write boundary before
discarding history. Registration and collection require a race proof: a reader
missed by collection can only observe a boundary at least as new as the captured
completed prefix. Reusable per-reader/per-writer slots are bounded by concurrency,
not by database keys. Do not add a per-key sequence cache or version map.

Memtable slots remain 32 bytes. Their hash slots identify the newest sequence;
all published immutable records remain in the existing record log until the set
is recycled. A delayed older record is appended to that log without overwriting
the latest slot. Historical Get uses the existing lazy ordered index and its
unindexed tail. Ordinary Get retains its direct hash lookup. Flush must account
for its selected version pointers in its existing memory reservation before
enabling history retention; no unaccounted duplicate sorting array is allowed.

For each user key, a merge keeps the newest version, the newest version visible
to each live reader boundary, and versions not yet known to be committed. It
does not retain every intervening update merely because one old snapshot exists.
Equal-key records are ordered by descending sequence. Tombstones remain ordinary
versions for snapshot selection. A winning bottom tombstone can remove the whole
key only when every needed read sees deletion and the existing outside-version
coverage proof succeeds. Empty read boundaries require no historical record.

Runs route each distinct user key once, regardless of retained version count.
Multi-version groups can span pages. The page-header continuation bit and fence
step-back must preserve access to the newest record in a group. All readers,
writers and compaction cursors must agree before multi-version SST output is
enabled. Persisted range tombstones will use the same read boundaries.

Long-lived snapshots and iterators will pin physical versions, not recycled
routing ids. M4 introduces monotonic physical file identities and deferred
deletion so such readers never hold up compaction. An internal historical
memtable lookup is not yet a database snapshot API.

Current evidence: the batch container's binary encoding, operation order,
ownership and malformed-input tests pass. A point Delete survives flush,
compaction and clean reopen, including an entirely deleted bottom and subsequent
reuse. Historical memtable lookup and selective history retention pass against
a shuffled sequence model, including late older publications and empty keys.
The rejected prefix implementation passed its concurrency tests; those tests did
not establish acceptable performance. Replacement tests require independent
point-write acknowledgement while preserving outstanding-writer GC coverage.
They pass with the 104 broader engine gates and native content/reopen checks.
The corrected candidate x9lk3szy completed the full performance protocol; its
load and RSS gates passed, but final-200k latency/rejections differ materially
from the controls. See `bench/checkpoints/20261005-point-writes/FINAL.md`; the
complete performance gate is not accepted.

The replacement batch prototype is specified in
`production/atomic-batch-decision.md`. A private budgeted image carries relative
sequences until a short complete-image publication assigns its global base.
Only later reservations wait during that handoff. Its focused concurrency,
flush and model tests passed, including ordinary/coalesced/fused modes and
serial/parallel sequence-base flush. The uninstrumented batch workload passed
its model/reopen checks, but performance is unresolved: 262.820 batches/s and a
4.930-second maximum Write, with an invalid post-run calibration. Get/Scan do
not yet filter at a captured snapshot boundary. Broader batch qualification
passed with write stalls; range integration and its additional regression are
undergoing refreshed qualification. Multi-version flush/compaction, snapshots
and performance gates remain open.

## Next independent read API: record sequence

`GetWithSeq` returns the value and its winning record sequence from the same
lookup. It must not issue a second read or use a run's maximum sequence for a
typed point record. The current Get merge already resolves exact memtable and
typed SST sequences; the API can expose that result without changing its routing
or memory representation. Legacy SST records retain their defined synthetic
sequence, the source run's maximum sequence. This does not reconstruct original
per-record sequences that legacy files never stored.

Return the winning deletion's sequence when a retained point or range tombstone
suppresses the key. Return `UINT64_MAX` when no record or covering marker was
observed, and on an error. A later Put returns its own sequence, including an
empty value. Value and sequence must come from the same successful range-epoch
attempt. The ordinary Get signature and frozen adapters remain compatible.

Qualification must cover active and queued memory, batch sequence bases, point
and range deletion, newer reinsertion, continuation records, legacy runs, typed
flush, compaction and clean reopen. This API alone is not a snapshot or a
transaction conflict protocol: retained history, a consistent captured boundary
and physical-reader ownership are separate M4 requirements.

Build-49 and all three new sequence-read modes passed. They cover retained
point/range deletion, ordered mixed batches, sequence bases, empty and binary
values/keys, continuation records, typed compaction and legacy/typed clean reopen.
The routed and fallback coverage fixtures assert zero point probes/pages when
a range is newer than the whole candidate run, while preserving later point
writes and the excluded end key. All 16 affected gates passed in 128.45 seconds,
including database_scan (90.63 seconds). No new performance measurement covers
this sequence API or range read pruning.
