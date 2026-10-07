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

After validation, one temporary family range lock drains conflicting writers
and transaction validation dependencies. It does not install a lock per input
key. Existing family memtables are flushed, a whole L0 generation is reserved,
and all imported records receive one global sequence. Later independent writes
use the following generation. A plain sequence reservation protects snapshots
and retention while routes are prepared; it does not hold the global batch
publication fence across copying or disk I/O. A snapshot requested during that
reservation waits for the complete import, using the existing snapshot-prefix
contract. Previously acquired snapshots continue to read their old versions.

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
Representative ingestion performance remains unmeasured.
