# Axiom C++ user guide

This guide describes the implemented C++ API in `include/axiom/`. Functionality
qualification and representative performance results are tracked separately in
[the production checkpoint](production/ACTIVE.md) and
[the workload reports](../bench/workloads/README.md). Passing a clean reopen does
not establish crash or power-loss recovery; those qualification milestones remain
part of [the readiness plan](production_readiness_plan.md).

## Open, use and close a database

`axiom::DB` owns the engine. Public headers keep engine internals out of the
application. Keys and values are binary byte strings; an empty value is a valid
value and is distinct from deletion. `Slice` borrows its input bytes for a call.
Returned `Get` values belong to the caller.

```cpp
#include "axiom/db.h"
#include <iostream>

int main() {
    axiom::Options options;
    std::unique_ptr<axiom::DB> db;
    auto status = axiom::DB::Open(options, "/data/example", &db);
    if (!status.ok()) { std::cerr << status.ToString(); return 1; }

    status = db->Put({}, "greeting", "hello");
    if (!status.ok()) { std::cerr << status.ToString(); return 1; }
    std::vector<uint8_t> value;
    status = db->Get({}, "greeting", &value);
    if (!status.ok()) { std::cerr << status.ToString(); return 1; }

    status = db->Close();
    if (!status.ok()) { std::cerr << status.ToString(); return 1; }
}
```

The example uses the public defaults for a new database. For an existing
database, load its recorded options with `LoadOptions(directory, &options)` and
supply required runtime callbacks before opening. `create_if_missing` and
`error_if_exists` control creation. Do not infer an existing database's complete
configuration from defaults: some internal and environment policy fields are
not yet consolidated into public `Options`.

The public facade prefixes all keys with a column-family identity. Its persistent
key-space marker prevents silently opening a plain-key internal-engine database.
Moving existing internal-engine data into this format requires an explicit
import; changing the API used to open the same directory is insufficient.

Check every `Status`. Treat `NotFound` as absence only when it is explicitly
returned; corruption and I/O failures are errors. `Close()` is the explicit
boundary at which the caller can observe shutdown errors. Release application
activity before closing. Snapshot handles and iterators can be destroyed after
close, but using them to read or reposition requires their original database to
remain open.

## Writes and visibility

| Operation | Implemented behavior |
| --- | --- |
| `Put` | Installs a new version, including empty or binary values. |
| `Delete` | Installs a typed point tombstone; later reads report absence. |
| `DeleteRange(begin, end)` | Deletes the half-open interval `[begin, end)`. |
| `Write(batch)` | Publishes an ordered batch atomically, including across families. |
| `Merge` | Adds an operand for the family's registered merge operator. |

A point tombstone propagates through non-bottom compactions. An eligible bottom
compaction removes the winning tombstone and covered older versions, including
their output routes. Snapshots or older versions in overlapping runs outside the
inputs can require retaining it. Deleting every key, including the entire bottom
level, is supported. Range deletion also has a whole-run reclamation path.

`WriteBatch` owns its encoded operations. Constructing or decoding a batch has no
database effects; `DB::Write` validates it and publishes it. Use family handles in
cross-family batches so that ownership can be checked. Operation order inside a
batch matters when multiple operations touch the same key.

WAL is enabled by default. Point operations, atomic batches, range deletes and
transactions support it. `WriteOptions::sync = true` waits for the write's WAL
prefix and any rotated predecessors to become durable before returning success.
With `sync = false`, publication precedes durability; a crash can lose recent
writes. The periodic barrier interval is a scheduling target, not a guaranteed
loss-window bound. Requesting sync with WAL disabled returns `InvalidArgument`.
See [the WAL contract](wal_design.md) for framing, recovery and error semantics.

With WAL disabled, acknowledged data can still reside only in memory. `Flush()`
publishes the current memtable data, and graceful `Close()` flushes accepted data
and joins admitted background work. Unfinished disk compactions may stop with
their durable recovery inputs preserved. Neither operation substitutes for the
full power-loss qualification. Process-crash and injected-I/O tests cover the
WAL-backed path separately. Inspect the returned Close status; storage failure
must not be treated as successful durability. Benchmark reports must state the
durability mode of every engine; WAL-off and synchronous results are separate.

`WriteOptions::no_slowdown` returns `Busy` before installation/logging when write
admission would wait. It is not an execution deadline. Lock timeouts govern
transaction lock conflicts, not all I/O or allocation work. See
[write admission](production/write-stalls.md).

## Snapshots, reads and iterators

`GetSnapshot()` returns a copyable registration. Put it in
`ReadOptions::snapshot` to read at that boundary. Every copy retains the history;
releasing one handle does not release another copy in read options or an
iterator. Releasing the last reference permits later compaction to reclaim
unneeded versions. Snapshots protect deleted values as well as overwritten ones.

`GetWithSeq` returns the sequence associated with the visible record. `MultiGet`
accepts arrays of keys, values and individual statuses; the overload with family
handles supports reads across families. Check the call status and each result's
status.

An iterator captures a consistent view at creation and supports `Seek`,
`SeekForPrev`, `SeekToFirst`, `SeekToLast`, `Next` and `Prev`. Bounds are half-open
and copied when the iterator is created. `Next` and `Prev` require `Valid()`.
`key()` and `value()` borrow storage until the next positioning operation. Always
check `status()` after traversal; an invalid iterator can indicate either the end
or an error.

`prefix_same_as_start` uses the complete seek target as the prefix. A new seek
resets that prefix. `SeekToFirst` and `SeekToLast` traverse all keys within the
bounds. A transaction iterator additionally captures the transaction's private
writes as they exist when the iterator is created.

## Column families and transactions

Families share one engine and its memory, workers and compaction policy.
`CreateColumnFamily`, `GetColumnFamily` and `ListColumnFamilies` manage persistent
names and handles. The default family cannot be dropped. Handles belong to one
open DB instance; foreign or dropped handles are rejected. Recreating a dropped
name assigns a new identity. Drop persists an intent, installs and flushes a
family range tombstone, and lets normal snapshot-aware compaction reclaim space.
An already-created iterator retains its earlier view. See
[column-family semantics](production/column-families.md).

Transactions retain a start snapshot and private point writes. `Commit` validates
written and `GetForUpdate` keys, then atomically publishes the writes through the
normal shared memtable pipeline. It does not create or flush a separate memtable
generation for each transaction. Optimistic validation uses locks for the actual
accessed keys; unrelated keys do not share a hash-stripe conflict identity.

The default isolation validates writes and `GetForUpdate` dependencies.
`TransactionOptions::serializable` additionally validates point reads.
Serializable iterator predicates currently use a conservative DB mutation epoch:
an unrelated concurrent write can cause `Busy`. This is a documented limitation
of range validation, not a fine-grained predicate-locking implementation.

Pessimistic mode retains point locks for writes and `GetForUpdate` until the
transaction ends. Savepoint rollback restores private writes but retains earlier
read dependencies and held locks. Lock timeout leaves previously held locks in
place. A detected deadlock aborts the requesting transaction and releases its
state. A successful commit or rollback ends the transaction; a failed commit
generally retains private state for inspection or rollback. Retry a conflict
using a fresh transaction and snapshot rather than repeatedly committing a stale
view. Each transaction has one caller; independent transactions can run
concurrently.

## Operators, TTL and compaction

Register merge operators and compaction filters by family name in `Options`.
Persisted operator bindings require compatible stable names on reopen. Application
callbacks must be supplied again; persisted options do not serialize executable
callbacks. See [merge](production/merge.md).

TTL is configured at family creation. Reopen loads a persisted duration when it
is omitted, and rejects changing it for an existing family. Expiration is
inclusive at the expiry timestamp. A snapshot fixes its read time as well as its
sequence; transaction private writes begin their TTL at commit. Compaction can
reclaim expired values after snapshot protection permits it. Application callbacks
see the original payload rather than the stored TTL envelope. See
[TTL](production/ttl.md).

`CompactRange` targets cohorts overlapping the requested half-open interval.
Omitted bounds cover the family. Whole cohorts can make physical work exceed the
requested interval. Existing snapshots preserve required history, and later
generations admit concurrent writes through normal admission. It is not a promise
to eliminate versions still needed by readers. See
[manual compaction](production/manual_compaction.md).

## Import, backup and encoding

`SstFileWriter::Write` creates an offline Directory bundle from strictly ordered
user keys, with a committed manifest. It supports values, point deletes and range
deletes. `IngestExternalFile` validates and copies the bundle, then publishes its
records at one sequence. Family and TTL settings must match. Source files stay
owned by the caller. A postcommit `Incomplete` result requires closing/reopening
to recover authoritative publication; do not blindly retry as though nothing
was installed. See [ingestion](production/ingest.md).

Checkpoints and incremental backups are described in
[the operations guide](operations.md). Reference encodings in `axiom/encoding.h`
provide ordered integer/byte tuples, table rows/indexes and graph adjacency keys.
Tuple prefixes omit the tuple terminator; use `prefix()` or the dedicated prefix
helpers for prefix scans. The library supplies storage layouts, not a SQL parser,
query optimizer or relational schema manager. See
[encodings](production/encodings.md).

## Current compatibility and qualification limits

The C API, RocksDB C-API shim, general statistics/logger interfaces and background
cancellation/resume APIs are not yet implemented. Their planned interfaces in the
readiness plan are not available functions. The remaining micro-workload matrix,
production configuration consolidation, error-to-Status coverage and deferred
crash/corruption/sanitizer qualification must remain explicitly tracked.

Graph, transactional relational and snapshot workloads exercise the same encoded
records and functional operations against Axiom and RocksDB. The relational
driver is TPC-C-style, with documented simplifications; it is not a compliant
TPC-C result. Performance claims require a completed valid comparison, including
models, cleanup and reopen, rather than an isolated fast interval.
