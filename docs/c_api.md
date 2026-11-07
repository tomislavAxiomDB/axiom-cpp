# Axiom C API, version 1

`include/axiom/c.h` is a C11-compatible interface to the public C++ `axiom::DB`.
Link the `axiom_c` CMake target; CMake supplies the C++ runtime and engine
dependencies. The public header requires only `<stddef.h>` and `<stdint.h>`.
The pure C integration tests are `tests/test_c_api.c`,
`tests/test_c_api_transactions.c`, `tests/test_c_api_admin.c` and
`tests/test_c_api_callbacks.c`.

The interface covers the native key/value database, transaction, backup and
external-file operations, including all public option fields and callback
families, plus the runtime logger API. It provides native batch encoding/visitation, snapshot metadata, and
independent statistics samples formatted for Prometheus. C++ overloads become
one C function whose NULL family selects the default. Defaults remain native;
correctness tests explicitly choose small WAL-on Directory fixtures, separate
from production and benchmark configurations.

This is an Axiom API, not a RocksDB C API shim. The separate relational facade
(`axiom/relational.h`) and encoding utilities (`axiom/encoding.h`) remain C++
interfaces. Statistics samples are opaque in C; use Prometheus formatting or
DB integer/string properties to inspect them. No raw storage or benchmark
device lifecycle is exposed here. Native limitations remain: transactions
have no DeleteRange, and exporting TTL families is not supported.

Recoverable background I/O errors stop new mutations while reads, snapshots,
iterators, transaction reads and rollback remain available. Automatic retries
continue, but successful retries alone do not reopen write admission. Call
`axiom_resume` explicitly: it returns Busy while failed work is still owned and
clears the latch only after every failed owner completed successfully. It never
clears WAL, terminal, registry or uncertain-publication errors that require
reopen. Flush and SyncWAL still complete earlier admitted work, then report any
retained error; neither clears it. New checkpoint capture is refused while
write admission is stopped. A rejected transaction commit retains its private
state for retry or rollback.

Inspect `axiom.background-error`, `axiom.failed-background-jobs`,
`axiom.background-recovery-requires-reopen` and `axiom.read-only-error` through
integer properties or the corresponding Prometheus gauges. Health remains
unready until explicit recovery acknowledgment; reading metrics never clears
errors. The RocksDB C compatibility header has no Resume function because the
pinned upstream C API has none.

## Ownership and concurrency

All creation functions return an opaque owned handle through `out`. On failure
they set `*out` to NULL. Pass an empty output variable; destroy an existing
handle before reusing that variable. Every handle has a matching destroy
function. Destroying NULL is safe. Destroy each non-NULL handle exactly once.
Invalid/dangling addresses and double destruction are caller errors; an opaque
handle must come from this library, not a copied or fabricated object.

Input slices borrow bytes only during the call. NULL with zero length is a valid
empty key/value, while NULL with nonzero length is invalid. Keys and values
are binary-safe, including embedded NULs. Directory paths are NUL-terminated
strings. Iterator bounds and batch operations copy their input bytes.

Get and string properties return owned `axiom_buffer_t` bytes. Initialize each
output to `{NULL, 0}` and call `axiom_buffer_free` before reuse. Buffers are not
NUL-terminated; use their length. Empty values succeed with `{NULL, 0}`;
NotFound is distinguished by its status. Free is idempotent on a cleared buffer.
MultiGet requires a caller-owned result array and initializes every element;
`axiom_results_free` frees values, not the array. Never pass an array that still
contains unfreed output values. Result buffers are independent of the database
and can be read and freed after database destruction.

CF handles, snapshots, snapshot-bearing read/export options, iterators, transactions and batches
retain the creating database's storage lifetime. `axiom_destroy` closes the
database even when children remain; those children can then be inspected for
metadata and destroyed safely, but database operations return
`AXIOM_SHUTDOWN_IN_PROGRESS`. A child cannot keep a closed database writable.
Resources held by the native database remain allocated until its final child
is destroyed. Prefer destroying iterators/read options/snapshots promptly.

Each CF, snapshot and batch belongs to exactly one open database. Passing one
to another database returns InvalidArgument, including reopening the same
directory. A NULL CF denotes the default family. Dropping a family invalidates
new reads/writes through its old handles; already-created snapshot iterators
retain their view until close. Recreating its name does not reuse its identity.

For a coordinator with its own durable request log,
`axiom_column_family_ensure` and `axiom_column_family_ensure_dropped` provide
conditional catalog recovery using a nonzero expected ID. Ensure creates only
the next unused ID (available through `axiom.next-column-family-id`) or returns
the existing exact name/ID/options. Changed options or identities fail. Drop
replay refers to the historical ID and leaves any replacement family intact.
Successful replay completes the catalog durability barrier. These primitives
do not persist a caller's request token or coordinate independent administrators;
the network service supplies that protocol through its registered sessions.

Read options copy a snapshot registration. Destroying the original snapshot
handle therefore does not release a snapshot still held by read options.
Setting the snapshot to NULL releases that copy. An iterator owns the view and
bounds captured at creation and can outlive its read options and CF handle.
Iterator key/value slices are borrowed until its next positioning operation or
destruction. CF names borrow from their CF handle; listed names borrow from the
list. A family list is an independent copy.

Ordinary operations on one database may run concurrently using independent
output objects and handles. Immutable options/CF handles can be shared for
reads; do not mutate options while another call uses them. A batch, transaction or iterator
is owned by one caller at a time. **Externally synchronize Close/Destroy with
all operations on that database and its children.** Do not race destruction of
any handle with its use. The C wrapper adds no global lock to point operations.

## Errors, atomicity and durability

Every status has a stable numeric code and a NUL-terminated diagnostic of at
most 255 bytes. The code is authoritative; messages can be truncated. A status
owns its diagnostic inline and never needs freeing. The implementation catches
all C++ exceptions at the boundary. Native status codes, including Incomplete,
are preserved; allocation and unknown exceptions map to Incomplete so failure
can be reported without allocating another error object.

`AXIOM_BUSY` from no-slowdown admission means the write was rejected before
publication/logging. It is not a wall-clock deadline. `sync` waits for the
complete write's WAL image to become durable and requires WAL enabled.
**An IOError or Incomplete from a write can mean the commit outcome is
uncertain. Never treat it as proof of rollback or blindly retry a non-idempotent
operation.** This is the same durability contract as the C++ API.

Batch appends copy their arguments and have no database side effects. A failed
append leaves previously accepted operations in the batch intact. Check every
append status before deciding to commit; an append error does not poison the
batch. `axiom_write` applies the accepted ordered program atomically across
families. Validation failures (including a dropped family) publish none of it.
Clear empties a batch but keeps its creating database identity.

MultiGet captures one consistent snapshot across its keys. Its return status
reports call-wide setup/execution failure; individual results report NotFound,
invalid keys or CFs, or read/result-allocation errors. Inspect both levels.
A call-wide failure leaves every result empty with that failure status; a
successful call may still contain failed individual results.

Call `axiom_close` and inspect its status for shutdown durability errors before
destroying the DB handle. Close is idempotent and returns its first result.
Destroy performs Close if needed but cannot report its result.
`axiom_begin_shutdown` is thread-safe and irreversible while the DB handle is
alive. It rejects new operations and wakes retrying I/O without joining workers.
Call it before draining active application callers, then call Close to finish
shutdown. BeginShutdown never substitutes for Close; synchronize Close/Destroy
with all callers, including concurrent BeginShutdown calls.

`axiom_sync_wal` makes the WAL prefix captured by the call durable, including
writes completed beforehand and already-published writes the caller observed.
It consumes no sequence and does not flush memory to SSTs. Concurrent later
writes may also be included. WAL must be enabled. A previous WAL I/O error
remains an error until reopen; finding a visible value alone never establishes
its synchronous durability.

## Iteration

Bounds are half-open `[lower, upper)`. A NULL bound pointer clears a bound;
a pointer to `{NULL, 0}` sets an actual empty bound. Reversed bounds are
InvalidArgument; equal bounds give an empty interval. Seek finds the first key
greater than or equal to its target; SeekForPrev finds the last key less than
or equal to it, both within the bounds. SeekToFirst/Last traverse the interval.
With prefix mode, the complete seek target becomes the prefix; first/last
positioning resets that prefix according to the native iterator contract.

Positioning functions return status. Valid is false at either end with an OK
status. Always inspect `axiom_iterator_status` when Valid becomes false, because
errors also make an iterator invalid. Next/Prev and key/value access require a
valid position; misuse returns InvalidArgument. A successful seek can reset a
positioning error. Never use an old borrowed key/value after repositioning.

## Transactions

Create optional transaction/write options, then call `axiom_transaction_begin`.
NULL options preserve native optimistic mode, a 1000 ms lock timeout, snapshot
isolation, and asynchronous WAL writes. Pessimistic mode retains native locks
between calls; serializable mode additionally validates reads. Iterator
predicates use the native conservative mutation epoch, so an unrelated write
can cause a serializable transaction to conflict. These flags change only the
requested transaction, not global engine configuration.

Transactions support Get, GetForUpdate, MultiGet, MultiGetForUpdate, Put, strict
Insert, Delete, Merge, savepoints, rollback and atomic commit across families.
They read from their fixed snapshot plus their pending writes. MultiGet has the
same call-wide and per-key status convention as ordinary MultiGet. A transaction
iterator captures pending writes at creation and survives transaction commit,
rollback or destruction; later private writes do not alter its view. It accepts
bounds and prefix options but rejects an explicit snapshot.

TrackForUpdate registers a dependency without reading. PutUntracked is an
advanced native operation for derived writes whose conflicts the caller already
owns through other tracked keys. These writes are invisible to the transaction's
reads and iterators; their keys must not repeat or overlap ordinary pending
writes, and TTL families are unsupported. RequireEmptyRange predicates hold
range ownership across validation and publication. UnlessPut waives its
predicate only when the final private program restores the specified key with
a Put. These predicates also do not support TTL families.

Destroy rolls back unfinished private work. Rollback is idempotent and can
release resources after DB shutdown. Finished transactions cannot be reused.
Check failed Commit results: native failures can leave a transaction active or
finish it, depending on the failure. In particular, IOError/Incomplete can mean
an uncertain published commit, never proof of rollback. Destroying or rolling
back such a handle does not undo an already-published mutation.

## Callbacks and lifetime

Create merge operators, compaction filters and clocks as opaque handles, then
bind them through database, family or SST options. Options and open databases
retain shared ownership; callback handles can be destroyed immediately after
binding. Callback context ownership transfers only when create succeeds. A
provided destroy callback runs exactly once after the last owner disappears,
possibly on the thread releasing that owner. With no destroy callback, the
application keeps context ownership and must retain it until all users are gone.
Destroy callbacks and clocks must not throw; clocks return UTC microseconds
since the Unix epoch and must keep the same epoch across reopen.

Names are copied, stable persisted format identities. Register the same names
and semantics on reopen, including callbacks for nondefault families. Merge
functions must be deterministic, associative in the native PartialMerge sense,
and safe for concurrent calls. Filter functions must be thread-safe and must
not reenter the database; applications should likewise avoid merge callback
reentry. The wrapper adds no per-key bookkeeping or engine serialization.

Successful merge callbacks emit exactly one result through the supplied
emitter, including a zero-length result when appropriate. The emitter copies
bytes immediately, so stack output buffers are safe. FullMerge's existing-value
pointer is NULL when no live base exists. Filters return Keep, Remove or
ChangeValue; only ChangeValue emits exactly one replacement. Never retain
borrowed inputs or the emitter/output context. Repeated emission, missing
required emission, invalid bytes, unknown codes and invalid decisions become
errors even when the callback ignores an emitter error. Merge errors propagate;
filter errors preserve the original value and increment native filter-refusal
statistics. Status callbacks may return non-NUL-terminated messages: the adapter
reads at most the fixed message size. Exceptions from merge/filter/source/visitor
callbacks are caught and converted before entering native worker code.

## Runtime logging

`axiom_logger_set_maximum_level` changes a live logger's verbosity without
replacing its sink. The update is safe alongside concurrent emissions; calls
already in progress may finish under the preceding level. Invalid levels leave
the setting unchanged. `axiom_logger_maximum_level` reads the current setting.

`axiom_logger_create` accepts a thread-safe write callback and optional flush
callback, with the same shared context ownership as merge/filter callbacks.
Enabled/maximum-level/name queries let applications avoid formatting disabled
messages. Log/Flush return diagnostic status and the failure counter remains
independent of database commits. A failing or throwing logger never establishes
that a database mutation failed or rolled back. Callbacks must not reenter the
emitting DB or retain borrowed component/message slices. Native Logger catches
callback exceptions as IOError; callback-returned status codes are preserved.

`axiom_logger_create_stderr` captures a private duplicate of stderr.
`axiom_logger_create_rotating_file` requires an explicit absolute OS filesystem
path, byte limit and file count (including the active file). The parent directory
must already exist. Raw database users must choose an off-device path: only DB
files belong on the raw device. There is no implicit file destination. The sink
uses native regular-file/symlink validation, a persistent `.lock` sidecar and
exclusive ownership. It preserves message bytes and appends one newline only
when missing. Oversized records are rejected intact. File I/O/rotation failures
remain sticky until the sink is recreated; Flush syncs file and directory.

Bind through `axiom_options_set_logger`; NULL restores native default
diagnostics. The DB/options retain the sink after its handle is destroyed.
Options loading preserves the runtime logger, and sink configuration is never
persisted in OPTIONS. `axiom.logger-errors` exposes diagnostic failures through
the existing integer-property API. This surface does not change engine or
benchmark configuration.

`axiom_options_set_abort_on_invariant_violation` selects the per-database
internal invariant policy. Its default is zero in every build. At boundaries
that support safe error propagation, zero reports permanent Corruption and
requires reopen; nonzero preserves the diagnostic and terminates the process.
Checked input corruption and environmental I/O errors do not use this abort
policy. The option does not make every internal failure recoverable: ownership
checks without a safe drain path retain their existing fail-stop behavior.
Set it before opening the DB. Options loading preserves the caller's choice;
the policy is never serialized into OPTIONS or inherited from a checkpoint.

## Backup, external files and diagnostics

Checkpoint creates a consistent Directory copy and requires a nonexistent
destination. Verify a sealed checkpoint before opening it for new writes.
Backup engines own independent repositories and support create, verify, list,
restore, delete and garbage collection. Repository contention uses native Busy
semantics. Restores never overwrite a destination, and restored files are
private copies. Backup lists own their metadata independently of the repository.
Information output structs are optional where indicated and are zeroed on
failure.

ExportRange copies live values from one snapshot in `[begin,end)` into a new
external bundle. Export options retain an explicitly supplied snapshot and
reject snapshots from another DB. A destination-family-id override supports
moving into a different family id. Export does not move/delete source keys or
export tombstones: the destination range must be empty or deleted first.
Ingest imports a completed external bundle at one sequence and retains caller
ownership of the source directory. Lock timeout/no-wait options have their
native admission meaning.

SST source callbacks yield strictly ordered keys. A record's key/value bytes
must survive until that same source's next invocation. Source context is
borrowed until Write returns; WriteParallel may invoke independent sources
concurrently. Each source is ordered, and adjacent source ranges must be
strictly disjoint, including DeleteRange endpoints. The writer validates the
native ordering and encoding contracts. Failed source calls leave an
uncommitted directory that cannot be ingested. Options preserve native family,
TTL, clock and tombstone-memory defaults unless explicitly set.

Approximate size reports on-disk record pages, excludes memtables, and can be
zero for a range inside one page. CompactRange follows native cohort boundaries;
physical work can extend beyond its logical interval. Statistics collection is
a cold diagnostic sample, not a consistent database read snapshot or readiness
test. Collect periodically, then format the independent handle as Prometheus
text 0.0.4, including after DB destruction. Formatting returns an owned buffer
and validates/escapes an optional UTF-8 instance label.

Batch Data borrows encoded bytes until batch mutation/destruction; SetContents
copies and validates before replacing the accepted program. Serialized family
ids are interpreted in the destination batch's DB, so importing bytes is an
explicit transfer rather than a foreign-handle operation. A failed import
preserves the existing program. Visitors borrow record bytes for each callback,
may stop by returning an error, and must not mutate the batch during iteration.
Snapshot sequence/time metadata remain inspectable after DB close. Native
snapshot time is zero when no TTL family requires a captured clock.

## Minimal example

```c
#include <axiom/c.h>
#include <stdio.h>

int main(void) {
    axiom_db_t* db = NULL;
    axiom_buffer_t value = {NULL, 0};
    axiom_slice_t key = {"key", 3}, payload = {"value", 5};
    axiom_status_t status = axiom_open(NULL, "/path/to/database", &db);
    if (status.code != AXIOM_OK) return 1;
    status = axiom_put(db, NULL, NULL, key, payload);
    if (status.code == AXIOM_OK) status = axiom_get(db, NULL, NULL, key, &value);
    if (status.code == AXIOM_OK && value.size) fwrite(value.data, 1, value.size, stdout);
    axiom_buffer_free(&value);
    axiom_status_t closed = axiom_close(db);
    axiom_destroy(db);
    return status.code == AXIOM_OK && closed.code == AXIOM_OK ? 0 : 1;
}
```

The example uses native defaults, including WAL on and asynchronous writes;
create write options and set sync for per-write durability acknowledgment.
Applications that need a specific validated configuration should set its
recorded scalar options explicitly or load them with `axiom_options_load`.

## Verification record

The 2026-11-04 frozen compatibility gate passed all seven CTest targets, including
`c_api`, `c_api_transactions`, `c_api_admin` and `c_api_callbacks` with the new
logger sink/ownership coverage. The other three targets qualify the separately
scoped RocksDB shim. This records functional fixture validation, not a
representative performance qualification or a full language-binding suite pass.
Evidence: `/mnt/nvme1/axiom-production-continuation-20261104/compat-fixed-status.json`
and `compat-fixed-tests.log`; source snapshot `qualified-source-compat` and
`source-compat-manifest.json` in the same evidence directory.
