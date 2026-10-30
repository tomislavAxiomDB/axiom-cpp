# Remaining metadata and relational execution costs

The shared-loader control loaded 999,561,142 entries in 554.704 seconds, but
committed 49,726.285 transactions/s versus 53,993.155 for the preceding fixed
loader. CPU time per commit increased 11.24%, while device read/write bytes
increased 2.21%/3.76%. This is a load improvement, not an overall performance
win. The unchanged native libraries rule out a native implementation difference
between those two runs; they do not establish the cause of the slowdown.

A separately labelled 60-second continuation of the completed database passed
business validation before and after execution. It preserved the engine profile,
96 callers, operation mix and synchronous commits. Its aged/reopened state,
short duration and profiling overhead prevent a throughput comparison.
Transaction threads consumed 1,340.83 CPU-seconds during a 59-second sampled
interval, about 89% of the process total. Background/coordinator threads present
at both sample boundaries consumed 149.42 CPU-seconds.

The 15-second user-cycle capture contains 44,250 samples with zero reported
losses. Rwlock acquire/release accounts for 2.50% of sampled cycles; allocator
routines account for over 10%. Rwlock callers include candidate resolution,
point/batch read preparation, native transaction operations and schema access.
Allocation callers include relational and native key encoding, typed row/string
construction, value decoding and transaction state. These observations identify
remaining work; they do not causally apportion the earlier regression.

The installed DWARF unwinder recovered few complete stacks. The saved register
and stack bytes permitted independent frame-pointer recovery, with native caller
frames for 43,437 samples and 98.61% of sampled cycles. The decoder checks frame
alignment, increasing addresses, captured-stack bounds and native ELF symbol
ranges. Library/driver frames that omit frame pointers can be skipped; caller
coverage is not a claim of complete exact unwinding.

## Metadata publication and reader lifetime

Published run metadata is immutable, but the writer maps relating route IDs,
physical runs, redirects, transitions and range tombstones are mutable. The
previous resolver acquired metadata/lifetime guards to select physical-run
leases. Disk I/O used those leases after releasing the guards.

The qualified negative-route candidate skips two metadata-lock acquisitions
when there is no point candidate and no persisted range-tombstone publication.
A sticky per-open flag preserves range visibility, including recovery. It also
defers an unused key copy. This candidate retains the route-lifetime guard and
was stopped by explicit user instruction on October 29 at 18:47 UTC. Its partial
measurements establish no performance gain; do not restart that experiment.

The requested immutable-view replacement is implemented and qualified for the
representative measurement. Writers publish run metadata, redirects, generation
bindings, transitions, range images and pending producer status together.
Readers pin this immutable publication through a thread-local hazard slot,
perform TRL routing, and validate that publication did not change during that
selection. A changed view retries selection before acquiring physical leases;
it does not repeat disk I/O. This closes the recycled-route-ID race without a
global foreground resolver lock. TRLMap's own synchronization is unchanged.

Resolution now returns physical leases directly. It no longer returns numeric
IDs for a second metadata lookup, locks compaction scheduler state per key, or
consults allocator recency after publication. MultiGet uses one pinned view for
its entire routing batch; scan setup acquires its runs from one view. Each path
releases the hazard before I/O. Existing physical-run leases protect the files.

The current-view reader path has no metadata, registry or retirement mutex and
no shared view-owner increment. A reader leaving a withdrawn view clears its
hazard and collects retired views under a separate retirement mutex, destroying
owners outside that mutex. This slow path is necessary so file reclamation does
not depend on another future publication. Collection allocates no memory on
reader exit. Publication uses SC pointer announcement/validation/scanning; a
scan either observes a protected view or the reader retries before dereference.

Views copy run-sized maps and share immutable physical metadata; they do not
copy per-record indexes or SST contents. Retired publications are reclaimed
against registered hazard slots, bounding retention by concurrent pinned views
rather than publication count. Writer allocation/copy costs and retained-file
space must be included in qualification and representative measurement. No
throughput or whole-engine lock-free claim is established by the implementation.

Tests cover held/stalled/nested readers, concurrent replacement, immediate
reclamation without a later publication, and actual point/batch/scan reads while
a metadata publisher is held. The old guarded resolver remains an independent
oracle only in `AXIOM_MERGE_LOCALIZE_VERIFY` builds. Qualification passed 43
release checks, 17 ASan/UBSan checks, eight verification-build checks with no
resolver mismatch reports, four standalone performance-library variants, and
complete bounded order-operation/table/restart parity with PostgreSQL and the
hand-managed adapter. Two exact read-count expectations now account for the
verification build's deliberate extra read; production expectations remain
unchanged. Progressive transitions, snapshot/range visibility, restart and file
lifetime are covered by these checks.

The unchanged 999,561,142-entry representative run started at 19:57:59 UTC on
October 29. Its completed workload and lifecycle measurements remain necessary
before claiming a performance improvement. Evidence and source hashes are in
`/mnt/ebs-archive/axiom-relational-metadata-view.20261029`.

**User boundary: TRLMap locks must not be changed in this phase.** Their sampled
cost is evidence only. Further work stays in database metadata publication and
transactional/relational repeated work and allocation.

Evidence: `/mnt/ebs-archive/axiom-relational-shared-load-v2.20261029`, particularly
`comparison-analysis.json` and `mixed-diagnostic/{thread-cpu-analysis.json,
perf-leaves.txt,frame-pointer-analysis.json,recover-frame-pointers.py}`.

## Measurement correction and dependency investigation, October 29

The metadata-view candidate loaded 999,561,142 entries in 625.739898 seconds,
versus 554.703908 seconds for the matched shared-loader control: 12.806% longer.
All 16 loaders finished within approximately 5 ms. Approximately load-bounded
resource samples show 12,147 versus 11,146 CPU-seconds (+8.98%), with read/write
bytes only about 0.26%/0.18% higher. These one-second samples locate the extra
cost on the CPU/waiting side rather than additional I/O volume; they do not
attribute it to map copying, hazards, or a specific lock. Load finished before
the diagnostic instrumentation below. No no-regression claim is supported.

The user redirected work toward measured contention, serialization and pipeline
dependencies, and explicitly authorized considering a substantial dependency
reorganization. No new engine implementation was selected or applied during
the following captures. Validated configuration and TRLMap locks are unchanged.

A 25-second passive sample of the running mixed workload found:

- 9,419 of 10,107 client futex observations at one condition-variable signal pair.
  Frozen-binary DWARF offsets, including independent drain/compaction condition
  variables, identify this as `wal_durable_cv_`.
- Over a 24.899858-second thread interval, clients consumed 558.93 CPU-seconds
  and 427.86 seconds runnable but awaiting a CPU. These are summed thread times,
  not elapsed critical-path times. The WAL drainer and sync worker accumulated
  7.127 and 5.495 runnable-wait seconds respectively.
- 2,500 instantaneous device samples averaged 32.76 outstanding requests; 1%
  were empty. Sampling can miss short gaps. A nonempty NVMe queue does not prove
  saturation, and low bandwidth alone does not prove device starvation.

The first sampled off-CPU collector failed timestamp/map-lifetime consistency
checks; all its duration/frequency results are rejected. The corrected collector
passed a bounded independent sleep/wakeup fixture, then paired 16,763 selected
switches in the engine; one wakeup could not be attributed and was excluded.
The trace covers six WAL workers, not every client or background operation.
Shares of the sync worker's sampled blocked time were 43.10% waiting for WAL
buffer completion, 21.98% in catalog-body I/O and 22.27% in catalog-header I/O.
The drainer's blocked time was 99.49% its work/predicate condition; the four WAL
writers' blocked time was 91.05% waiting for queued work. These percentages have
different per-role denominators and must not be added into an engine speedup.
Independent schedstat deltas during the corrected capture show the sync worker
used 3.889 CPU-seconds and waited runnable for 2.604 seconds over 15.931 seconds.

A separate 15-second user-cycle capture contains 1,150 samples with no reported
loss. Leaf resolution covers all samples; default call-chain unwinding is poor
for the sync/write workers, so missing stacks are not interpreted as absent
work. The drainer spent 30.67% of its sampled user cycles in memcpy/memmove;
the sync worker's largest leaf categories include Volume::Sync, catalog-node
encoding and copying. These are worker-local observations, not whole-process
percentages or proof of the load regression's cause.

The mixed run was instrumented at 20:32:20–20:32:36 and 20:37:16–20:37:32 UTC.
Any eventual full mixed result must carry that limitation. Passive sampling used
4.36 CPU-seconds over25 seconds; no clean-performance claim should conceal it.
Several existing device cumulative timing counters jump backward or implausibly
forward. Their latency/weighted-queue deltas are excluded; byte/operation counts
and sampled instantaneous outstanding requests are reported separately.

Evidence: `/mnt/ebs-archive/axiom-relational-metadata-view.20261029`, including
`load-measurement-comparison.json`, `MEASUREMENT-DECISION.md`, and
`passive-waits/{analysis.json,wal-chain-summary.json,owner-leaf-analysis.json,
owner-trace-status-r2.json,collector-fixture-result.json}`. Rejected captures
and their quality failures remain archived.

## Dependency reorganization under consideration

The measured mixed path is:

```
transaction validation/key ownership
  -> reserve and fill framed WAL cells
  -> publish memory, release transaction ownership
  -> request durable prefix and wait

WAL drainer: cells -> flat serialization buffer -> packing stage -> write slots
sync worker: select/refresh complete-frame prefix
  -> wait for that prefix's data jobs and predecessor-file retirement
  -> pool commit mutex
  -> encode dirty catalog state
  -> data durability barrier
  -> synchronous catalog body write
  -> synchronous catalog header write
  -> catalog durability barrier
  -> publish durable prefix and broadcast
  -> clients reacquire/wake and resume
```

Full WAL blocks and one prepared successor already overlap the active barrier.
The existing held-barrier tests prove this. Adding an asynchronous queue with
the same completion chain would not remove the measured dependencies.

The real requirements are complete recoverable frames, data durable before a
catalog state can make it reachable, monotonic acknowledgement of only covered
prefixes, correct rotated-file coverage, sticky failure propagation, no rewrite
of acknowledged pages, and no reuse of extents still reachable by recovery or
readers. Buffer/worker/resource bounds remain unchanged. Neither holding a
global commit mutex across all preparation nor a particular allocation/copy
representation is itself a user-visible durability requirement.

Evaluate these connected design changes before selecting implementation:

1. **Explicit completion dependencies.** Represent an admitted commit group by
   its immutable WAL prefix, data-job completion boundary, file-generation
   dependencies and required catalog revision. Separate prepared, data-complete,
   durable and acknowledged states. Once a group's dependency set is closed,
   later arrivals must not silently extend its completion obligation. Preserve
   current group coalescing and write amplification; freezing every small arrival
   into a padded write would violate the reason for the existing pending-tail
   design. No unbounded ticket queue or new configured capacity is proposed.
2. **Overlap preparation with predecessor I/O.** Examine whether next-group
   catalog preparation and WAL packing can execute while the current catalog
   commit is in flight. A prepared image must own immutable bytes and exact
   revisions; holding the allocator/inode mutex through I/O is unacceptable.
   A second full catalog image cannot be added outside existing memory bounds.
   Removing existing intermediate copies could fund bounded overlap, but its
   ownership and transient-byte accounting must be explicit before coding.
3. **Reduce serial catalog I/O boundaries.** Body and header are adjacent and
   recovery validates both checksums. Investigate one complete-frame submission
   rather than a body completion followed by a header submission. The required
   data-before-catalog and final durability barriers remain. This needs explicit
   proof for torn bodies, torn headers, epoch reuse, short writes and failure
   recovery; a successful pwrite or fewer syscalls alone is not that proof.
   Existing crash-injection boundaries must retain meaningful coverage.
4. **Decouple WAL durability from unrelated catalog work.** Today's pool sync
   captures all dirty nodes. A larger redesign could persist stable WAL extent
   mappings separately from each acknowledgement. It must first solve sparse
   page validity, stale bytes in reused extents, exact recoverable EOF, segment
   identity and retirement. Preallocating space and declaring it valid is not
   sufficient. This is a recovery/representation change, not a tuning switch.
5. **Release only satisfied waiters.** Determine whether broadcast wakes clients
   whose prefixes remain uncovered and creates scheduling contention for the
   workers that must finish them. Group-specific notification may remove that
   work, but must handle late registration, failure, shutdown and waiter lifetime
   without creating a new shared admission bottleneck. Current measurements
   establish runnable delay; they do not yet count redundant client wakeups.
6. **Remove serial copies only where they gate progress.** The drainer currently
   copies already encoded frames through ring, flat buffer and packing stage.
   Examine transferring bounded buffer ownership or writing directly into a
   reserved stage while retaining complete-frame/rotation order. Parallel fill
   may finish out of order; completion tracking must not acknowledge a hole or
   let a stalled producer consume unbounded memory. CPU-copy percentage alone
   is not proof that the drainer is saturated; it mostly waited in the observed
   mixed interval.

The new metadata view is a separate rejected no-regression candidate. Its load
CPU increase still needs load-path attribution. Do not bundle a WAL redesign
with another metadata rewrite and then call an aggregate result explanatory.
If metadata publication/reclamation is shown to gate progress, examine immutable
descriptors for affected routes and bounded reclamation off client critical
paths, rather than copying all maps or replacing one global gate with another.
Any such design must preserve coherent route resolution and ID-reuse/file
lifetime safety without modifying TRLMap's synchronization.

Next implementation selection must follow a measured consequential dependency
and a reviewed replacement graph. Tests must hold one group/operation and prove
independent work reaches its I/O boundary, then verify ordered acknowledgement,
recovery, error/drain handling and memory bounds. End-to-end acceptance remains
load plus the full mixed workload, cleanup/reopen and resource costs. The
investigation and this design record do not constitute a delivered speedup.


## Load attribution and readable-memory ownership, 2026-10-29

The two completed, instrumented full-load attribution arms took 568.151393 s
(control) and 574.973820 s (metadata-view candidate), a 1.2008% elapsed increase.
Both passed validation and restart. This does not reproduce the earlier 12.806%
increase at that magnitude, and does not establish that the difference is noise.
The packet is `/mnt/ebs-archive/axiom-relational-load-attribution.20261029`.
No further control run is planned; acceptance reuses the completed baseline.

The most frequent sampled foreground futex stack resolves to
`Database::GetOnce` acquiring `flush_queue_mutex_`. That mutex protects worker
scheduling but was also required by every insertion's duplicate probe to capture
immutable memory owners. Readers then incremented/decremented every captured
set's shared reader count. The metadata publication itself was not established
as a dominant CPU contributor in either load window. Sampled blocked time is
summed thread time, not an estimate of recoverable wall time.

The implemented candidate separates readable immutable-memory membership from
queue and worker assignment. Readers pin one immutable membership image using a
per-thread hazard slot. A scheduling transfer or retry does not change membership
and needs no publication. The existing scheduler lock still serializes scheduling
and membership changes; short reads no longer join that lock. New membership is
published before the active owner is withdrawn; completed memory is withdrawn
only after its disk representation is visible. Existing readers retain its bytes
until they finish. Short memory pins are released before routed disk I/O.

This removes reader-versus-reader queue serialization, reader-versus-flush-worker
interference, repeated immutable-set ownership increments and decrements, and
redundant probing when rotation exposes the already-probed active set again.
It does not establish device starvation as the original bottleneck, nor does it
remove the separate WAL durability dependency chain described above.

Prepared publication reserves all fallible storage before an ownership handoff.
It does not retain the retirement mutex during WAL or admission work. Publication
commits without allocation, and reclamation does not require another future
publication. Descriptors and their set arrays are charged to snapshot-reader heap
accounting; physical memtables remain charged until final retirement. No engine
resource setting, TRLMap code, or benchmark workload changed.

The focused release tests passed: a real flush is held at metadata publication,
then point reads, MultiGet, scan and conflict checks finish while both metadata
and scheduler locks remain held. After withdrawal, an old membership pin delays
reclamation while new readers still finish. The generic prepared-publication test
also proves old readers can release during preparation, late registrations remain
safe, and commit performs no allocation. These are dependency and lifetime
proofs, not performance results. Broader release, recovery, ASan/UBSan and exact
performance-binary qualification are in progress before the representative run.
Source and qualification receipts are in
`/mnt/ebs-archive/axiom-relational-readable-memory.20261029`.

Qualification completed: 77 release/focused checks, 23 ASan/UBSan checks, eight oracle checks, four exact performance-binary variants, and PostgreSQL/hand-managed operation parity including reopen all passed. The full representative candidate started 2026-10-29T22:25:22Z; no performance acceptance result is available yet. Its sealed packet is `/mnt/ebs-archive/axiom-relational-readable-memory.20261029/representative-axiom-r1`.
