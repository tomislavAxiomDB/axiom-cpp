# Future transaction logging and WAL durability path

Status: design for later work, 2026-10-23. This document changes no engine,
benchmark, storage, or configuration behavior. The v32 engine and active runs
remain unchanged. Implementation and experiments require separate authorization;
validated allocator, worker, memory, cache, routing, and compaction settings stay
fixed unless the user explicitly approves a deviation.

## Current contract and question

Could compact transaction commands reduce synchronous commit cost, and could a
different storage path make the required durability boundary cheaper? These are
independent hypotheses: fewer logged bytes do not remove a storage barrier.

The current [WAL contract](wal_design.md) already logs logical writes rather
than physical pages. A transaction validates its observed keys, materializes
its chosen writes and TTL timestamps, publishes, releases ownership, and waits
for durability ([Transaction::Commit](../src/db.cpp#L1207)). A frame contains the
complete ordered write batch, first sequence number, lengths, and checksums
([EnqueueWalBatch](../src/database_wal.cpp#L7)). Put carries value bytes; Merge
carries its operand. Recovery restores original operation sequence identities
and skips the durable flush-coverage prefix
([ReplayWal](../src/database_wal.cpp#L152)).

Synchronous requests trigger the next eligible barrier immediately; the 5 ms
timer applies to asynchronous logging, not an intentional synchronous delay
([drainer](../src/database.cpp#L11595)). Waiting can still include outstanding
data, an earlier barrier, and rotated-file retirement. Publication and durability
are distinct; an error or crash before the reply can leave an uncertain outcome.

## Three representations

| Representation | Example | Necessary recovery information |
| --- | --- | --- |
| Existing exact writes | `Put(account, serialized_balance)` | Keys, resulting bytes, sequence identities, batch boundary. |
| Operation or delta | `Add(account, 10)`; existing `Merge(key, operand)` | Stable operation semantics, original identity, and the correct base/version. |
| Transaction command | `Transfer(source, destination, 10)` | Versioned command, arguments, chosen outcome, deterministic inputs, and required read state/order. |

Exact writes support arbitrary caller computation without recovering that
computation. Deltas can avoid copying unchanged value bytes, but an addition is
not naturally idempotent. Command logging can compress a large derived write set
substantially; a command carrying arbitrary replacement values may save little.
It moves work into recovery and may introduce dependencies absent from exact
write replay. Measure encoded bytes and replay cost before choosing it.

The arbitrary transaction API cannot infer a safe command from calls to Get and
Put. A caller may branch on reads, consult another service, obtain randomness,
or generate identifiers. Re-executing against today's state can change keys,
amounts, or whether a transaction commits. Merely recording a command name and
arguments is insufficient.

## Optional deterministic command API

Keep existing transactions on exact-write redo. Consider an explicit registry
of command identifiers and immutable versions, with bounded input/output sizes.
A candidate record includes command/version, schema and operator versions,
arguments, transaction identity, assigned operation sequence range, and captured
inputs needed to reproduce the already-validated outcome.

Capture timestamps, TTL deadlines, RNG results or a specified reproducible
generator and seed, generated IDs, and external responses. Specify arithmetic,
overflow, encoding, iteration order, and error behavior. Recovery must not call
external services, perform irreversible side effects, or re-decide conflicts.
It reproduces the committed decision; application retry deduplication requires
an explicit durable request-ID contract and is separate from replay deduplication.

Start with commands whose expansion depends only on logged inputs. A command
that reads database state additionally needs the original read versions or a
proven reconstruction of that snapshot, including absent keys and range reads.
Replaying in commit order alone does not recreate every original snapshot.
Retaining those versions or logging selected read results may erase the byte
savings; use exact-write fallback when the contract cannot be established.

Do not assume physical WAL order equals operation sequence order. Existing
recovery can replay exact versions by identity; state-dependent commands require
a defined dependency order across files and concurrent transactions. Independent
commands may replay concurrently only after their dependencies are satisfied.
Preserve the guarantee that a dependent synchronous commit, including a read-only
commit, makes its observed predecessors durable.

Retain required decoders until all dependent logs are covered. Unknown command,
schema, or operator versions must fail opening before mutation. A new format
must read existing v3 logs, reject unsupported required features, and define
upgrade/rollback rules. No format reinterpretation or automatic destructive
migration is acceptable.

Emit a commit-bearing command only after validation and successful preparation
of its full effect. If early intent logging is useful, require a separate
checksummed commit record referencing the complete intents and dependencies;
uncommitted intents never replay. A complete record may survive without an
acknowledgement. Neither checksum validity nor write completion proves that
acknowledgement is safe.

## Storage-path hypothesis to measure first

The pool path has a concrete serial dependency. Pool `fsync` invokes
[`Volume::Sync`](../src/storage_io.cpp#L405) through the
[descriptor wrapper](../src/storage_io.cpp#L989). It holds `commit_mutex`,
captures dirty catalog state, executes a data durability barrier, writes catalog
body and header, then executes a second barrier when catalog changes exist.
WAL extension and newly valid pages dirty that catalog
([write completion](../src/storage_io.cpp#L708)). Thus frequent WAL sync can
include global metadata work and wait behind other pool commits. A clean,
non-checkpoint sync performs only the first barrier.

This ordering is established by source, not a measured attribution of current
transaction throughput. Removing it is a candidate only if critical-path
measurements show material data/catalog or commit-mutex time. Simply bypassing
the catalog is unsafe: durable bytes are useless if recovery cannot discover
their allocation, ownership, validity, or committed extent.

Consider durably reserved WAL segments with stable extent mappings and an
independently recoverable append stream. Persist segment ownership, database
identity, generation, and discoverability before acknowledging any use. Recover
the valid prefix from checksummed records and bounded segment metadata instead
of updating global logical-file size/validity on every append. Capacity and
workspace derive from approved budgets; preallocation cannot silently consume
unbounded space or change the allocator.

A candidate append protocol completes all required data and a sealed group
record, performs the required device barrier, then advances the in-memory
acknowledgement prefix. Each group identifies its generation, byte boundaries,
dependencies and checksum coverage. Recovery accepts only complete groups with
complete referenced data; a marker that persists ahead of its data is not
sufficient. A single final barrier is a hypothesis requiring a precise device
ordering contract and crash proof, not an assumed optimization. Older valid
prefixes must survive torn new groups and later appends without page rewrites.

Avoid turning a separate durable head update into another per-group barrier.
Catalog work remains necessary for segment acquisition and retirement; amortize
it across segments while keeping foreground data submission independent. Global
device flushes may still interfere with unrelated writes even if the software
catalog dependency disappears. Preserve bounded queues and immutable barrier
dependency snapshots ([sync worker](../src/database.cpp#L11454)).

## Recovery and reclamation invariants

1. Every acknowledged transaction has discoverable, complete redo sufficient
   to reproduce its chosen effect. An aborted transaction has no replayable
   commit proof; partial transactions remain invisible.
2. Original transaction/operation identities survive replay. Repeated recovery
   and partial flushes cannot apply deltas twice. Commands need coverage for
   their expanded sequence range, including a partially covered command.
3. Durable SST coverage precedes log retirement. A retired segment is reusable
   only after durable removal of its old ownership and release of all readers,
   writers and I/O references. Generation checks reject stale bytes after reuse.
   Preserve the current [coverage proof](../src/database_wal.cpp#L100) and
   [pool reclamation conditions](../src/storage_io.cpp#L391).
4. Failed barriers never advance acknowledgement. Recovery validates lengths,
   checksums, versions and dependencies before applying records. Memory,
   preallocated capacity, and recovery workspace remain bounded.

Required qualification extends [WAL durability tests](../tests/test_wal_durability.cpp#L79):
every truncation boundary; torn/checksum-invalid data and commit records;
reordered completions; crashes before/after reservation, barrier, coverage,
retirement and reuse; missing predecessors; unknown versions; repeated crashes
during replay; partial command coverage; non-idempotent deltas; TTL/RNG/ID
reproduction; and concurrent read dependencies. Hold a barrier and prove
independent data reaches I/O while acknowledgement and reclamation remain gated.
Process-exit tests alone do not certify power-loss ordering.

## Decision and acceptance

First reuse existing measurements, then collect only missing observations that
select between byte reduction, metadata-path changes, or neither. Separate WAL
payload, framing, padding and catalog bytes per committed transaction; count
commits per barrier. Attribute elapsed critical-path time to serialization,
admission, data completion, retirement, commit-mutex wait, first barrier, catalog
write and second barrier. Do not add overlapping thread waits as wall time.

If bytes dominate, evaluate bounded deltas or deterministic commands against
exact writes. If metadata/barriers dominate, evaluate segment durability without
changing transaction representation. If neither dominates, reject both as the
next performance change. Compare representative completed throughput, latency
distribution, RSS, storage amplification, recovery time and cleanup against a
valid existing baseline with identical approved settings. Accept only a verified
end-to-end improvement preserving all durability and memory contracts.
