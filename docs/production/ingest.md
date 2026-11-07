# Offline runs and atomic ingestion

`SstFileWriter::Write` consumes a callback yielding strictly ordered user keys.
It writes a new directory containing native typed SSTs, `.rmeta`, full-width
`.trl` witnesses, and checksummed range sidecars when needed. Values may be
empty; point deletes and half-open range deletes have distinct record types.
All stored sequence deltas are zero. A checksummed `EXTERNAL` manifest is
committed last, after file and directory sync. An incomplete directory is not
ingestible. The writer accepts a family id and optional TTL/clock explicitly;
TTL timestamps start when the offline write begins.

`DB::IngestExternalFile` copies that directory into a private staging namespace,
checking file sizes and checksums during the copy. Native decoding then checks
point ordering, family prefixes, tags, TTL envelopes, record-start fences,
range sequences and every full-width witness against its corresponding key.
The manifest must name exactly the required native files. Source files remain
owned by the caller and can be imported again. Family id and TTL duration must
match the destination; an empty valid bundle is a no-op.

After validation, one temporary range lock covers the hull of the decoded
points and range tombstones. It drains conflicting writers and transaction
validation dependencies without excluding same-family keys outside that hull.
Sparse inputs still exclude gaps inside their hull; there is no lock per input
key. The short native admission boundary seals the active memtable, reserves a
whole L0 generation and gives all imported records one global sequence. Later
independent writes use the following generation. A plain sequence reservation
protects snapshots and retention while routes are prepared; it does not hold
the global batch publication fence across copying or disk I/O. A snapshot
requested during that reservation waits for the complete import, using the
existing snapshot-prefix contract. Previously acquired snapshots continue to
read their old versions.

Ingestion no longer unconditionally drains all SST flushes. With WAL enabled,
it makes the captured preceding WAL prefix durable before committing the import
marker; old memory can remain readable while its SST flush finishes. This does
not advance the SST coverage proof. With WAL disabled, marker commit still
waits for durable publication of preceding memory owners, but excludes later
generations from that wait. File installation and routing can overlap this
earlier flush work. Sealed partial L0 cohorts close when their last memory/run
owner finishes, including a parked coflush singleton. Existing immutable
capacity limits, write admission and storage backpressure still apply; this
change does not promise uninterrupted writes under resource pressure. Public
`Flush` behavior and all engine settings remain unchanged.

Fresh offline witnesses initialize the reserved generation using the existing
TRLMap birth and bounded insertion APIs. This is the OPS-2 import path, not a
change to live compaction's prohibition on reusing durable witnesses. Routing
parameters, memory contracts, worker counts, allocators and storage settings
are unchanged. Unpublished routes remain suppressed. Data and metadata are
durable before a marker rename commits recovery authority; metadata and route
visibility then change together under the short read-retry epoch.

The commit marker is the recovery boundary: a crash before it leaves the old
database authoritative; a crash afterward recovers the complete import. A
precommit failure rolls back the reserved generation. An error after marker
rename can return `Incomplete`; the facade then requires reopen rather than
continuing writes against an uncertain publication. The source is never moved
or deleted. Uncommitted crash leftovers do not become live runs.

At the shared sequence, explicit point records win over a covering imported
range tombstone. A later ordinary write wins over either. TTL expiry stays tied
to offline creation, so import does not extend a value's lifetime. Existing
snapshots retain their captured read time. `IngestOptions` controls conflicting
point/range lock admission only; validation and copying still perform I/O.

Gate118 passed eight tests, including ingestion in both routing modes, old
snapshots, common sequence identity, point/range deletion, independent-family
write progress, conflicting writes/transactions, rollback, clean reopen and
crashes immediately before/after marker commit. The writer, transaction, batch
and manual-compaction regressions also passed. Gate117 stopped compiling the
test on a missing `fcntl.h`; it did not execute tests. Gate119 passed9/9,
including a100K-record import across multiple SSTs and witness buffers,
serializable range dependencies and TTL. Gate120 passed both ingestion modes
with postcommit errors, refusal of subsequent reads/writes until close/reopen,
recovery of the full committed image, and WAL-enabled flush/import/reopen.
The 2026-11-04 continuation qualified same-family hull exclusion and replacement
of the unconditional flush drain. The former implementation fails the exact
outside-hull ownership progress assertion. A separate former-core test fails
the assertion that WAL-backed ingest completes while a preceding SST fsync is
held. The candidate passes these cases, retained snapshots/compaction/reopen,
WAL-off preceding-versus-later flush ordering, rollback, crash recovery with an
old SST still held, partial-cohort closure and coflush singleton progress.
Root's native-v3 gate passed 36 cases, followed by three corrected fixtures
against the same native engine; all 39 focused cases passed. The corrections
were crash-child fork/exec setup, a fixture family-layout marker and an obsolete
statistics-name assertion, not engine changes. Evidence is under
`/mnt/nvme1/axiom-production-continuation-20261104`, including
`native-v3-fixture-recheck/status.json`.

Historical serial 100M-key range-move timings are documented in
`cluster-primitives.md`. The November 5 matched live-ingest pair measured
import at 25.7161 s before versus 23.4057 s after, and the following public
Flush at 0.493766 s versus 17.433 s. Import plus Flush therefore increased
from 26.2099 s to 40.8388 s in that pair. This is a real flush-latency
observation, not an established equal-work throughput regression or improvement.

The saved traces identify the longer Flush's dependency: three flush workers
waited over ten seconds for L0 generation slots still owned by the imported
100M-record run. Its 13.90-second compaction retired that generation and allowed
the pending flushes to finish. The allocator cannot mix a newer generation into
the old routing space before whole-generation retirement. The baseline did not
hit this allocation wait: its imported-run compaction remained unfinished at
Close and completed in 18.37 seconds after reopen. Its short Flush thus did not
include the same completed maintenance work. Concurrent writes also differed:
53,491,000 before versus 47,829,000 after, changing verification work.

Evidence and a reproducible saved-log check are in
`/mnt/nvme1/axiom-production-continuation-20261104/ingest-flush-investigation-v1/`.
The original measurements remain unchanged. Correctness and concurrency gates
pass; performance acceptance remains open. Any follow-up optimization must
preserve generation isolation, durability, ordering and the configured resource
bounds, and compare equal writer work and a common maintenance endpoint.

The November 6 fixed-work raw-device comparison now verifies removal of the
multi-minute foreground write stall. Logical generation age is separate from
the configured physical L0 slot: the allocator prefers the existing modulo
placement, but can use another entirely free slot when an imported generation
still occupies that placement. A generation keeps its binding until all of its
owners retire; recovery rejects mixed ages within one slot and generations
split across slots. Routing uses the actual allocated bucket range. No extra
slots, routing space or configured memory are added. Existing `.l0gen` fields
persist the binding; reopening a non-modulo binding with an older binary is not
a supported downgrade claim. The shared I/O admission gate also closes a lost
wakeup between arrival publication and selector retirement, without changing its
weighted policy or fast path.

The accepted comparison imported one billion source records while completing
exactly 500 million independent writes, then waited for natural maintenance and
checked both complete 1.5-billion-record models across actual raw-pool reopen.
The worst completed 1,000-write batch was 51.102 ms, versus 50.528 ms in the
retained original control. Earlier rejected copy and grouped-routing candidates
had stalled a batch for 380.955 s and 157.695 s respectively. The fixed-work
interval through destination quiescence fell from 1,153.243 s to 370.260 s;
the full native lifecycle fell from 5,251.686 s to 4,737.390 s. Peak RSS was
1.08% lower. Each independent lifecycle used raw `/dev/nvme2n1`, the unchanged
2 TiB logical pool and complete physical resets before and after the run.
Logs, reports, builds and diagnostic artifacts remained on the separate device.

This result establishes the foreground stall reduction in that workload, not
uniform improvement in every metric. The write-batch p99 histogram upper bound
rose from 512 us to 1,024 us; process read/write block counts rose by 11.41% and
12.31%. The two exhaustive model scans still took 1,752.07 s and 1,725.70 s,
whereas destination reopen itself took 16.50 s. Slow scans, the separately
recorded E throughput/tail-latency concerns and earlier intermittent raw-harness
aborts remain open. A successful run does not establish an abort fix. Full-scale
model checks are final acceptance checks for a viable candidate; iteration uses
focused correctness fixtures. The accepted result and its retained caveats are
in `ingest-compaction-performance-v1/assessment-gate-raw-1b-v3.json` beneath the
evidence root above.

The subsequent continuing-iterator change also completed its representative
comparison. After exhausting a forward group, an iterator can fill both of its
existing 16 KiB slabs together. Bounded `Scan` retains its original planner.
No extra data slab, configured worker, cache, queue depth or TRLMap setting is
added. Accepted I/O completes before buffer ownership is released, and errors
in a speculative suffix are surfaced when that suffix is demanded.

The two complete 1.5-billion-record model scans took 1,368.721 s and 1,356.341 s,
21.88% and 21.40% less than the accepted gate control. The full native lifecycle
fell from 4,737.390 s to 3,911.949 s (17.42%). All 500 million writes completed;
the worst 1,000-write batch was 50.731 ms and the p50/p99 histogram bounds stayed
at 256/1,024 us. Peak RSS increased 0.16%, with unchanged configured resource
bounds. Both model checks, source deletion/state checks, actual raw-pool and
database reopen, full physical device resets and permission restoration passed.

Qualification included 32 focused tests in each of Release, ASan/UBSan and TSan,
plus negative controls proving that the previous core lacked paired iterator
reads and the rejected broad candidate changed bounded-scan submission. The
unchanged 1B E and A workloads ran before the raw fixture and representative
candidate. Against the original gate, E throughput was 3.01% higher and A was
1.25% higher; E was still 4.16% below the separate faster unchanged-core control.
The A/E assessment retains tail-latency, reopen and routing-FPR variation.

These are measured improvements for one retained control and one candidate,
not statistical or universal performance guarantees. Routing bits per entry
excluding fences were 10.7145 versus 10.6970 after import, and 10.6796 versus
10.4092 after reopen; no identical-routing-memory claim is made. The raw model
workload does not measure point-query FPR. Post-reopen maintenance also varied
(0.827 s versus 65.204 s), so not every saved lifecycle second is attributable
solely to paired reads. At this stage the serial exhaustive checks still took
about 22.5 minutes; earlier intermittent raw-harness aborts remain unresolved. Final
evidence is in `scan-buffer-fill-v2/assessment-scan-raw-1b-v3.json`; the full
control was reused rather than rerun. Focused fixtures remain the iteration
path, with full-scale model checks reserved for final viable candidates.

The accepted parallel verifier subsequently reduced those checks to 363.199 s
and 363.052 s, about 73% less, using the same engine and configuration. Eight
independent iterators divide the complete keyspace into half-open ranges under
one shared snapshot. Each checks exact keys and values; missing and unexpected
records, iterator failures and worker exceptions fail verification. Every
accepted worker is joined before releasing the snapshot or model. Metadata is
bounded by the worker count, with no additional per-record index.
The live range-move harness requires an explicit `--verification-workers`
argument. The accepted protocol uses eight and checks this separately from
the unchanged engine and writer configuration.

Both complete 1.5-billion-record models and all 500 million writes passed,
including reopen and full physical NVMe2 reset. The native lifecycle fell from
3,911.949 s to 1,908.596 s (51.21%); peak RSS fell 0.37%. The worst 1,000-write
batch was 50.756 ms versus 50.731 ms. Release, ASan/UBSan and TSan fixtures also
passed, including deliberately held workers, concurrent writes, partition
boundaries and failure draining. Avoided key/value string copies contribute to
the result alongside parallelism; this is not an isolated scaling measurement.
Evidence is in `parallel-verification-v1/assessment-parallel-raw-1b-v1.json`.
This verifies the requested scan improvement, while the broader production plan
and previously recorded abort/FPR/workload-variation caveats remain open.
