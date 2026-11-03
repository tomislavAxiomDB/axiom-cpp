# Embedded relational layer: design and execution plan

Status: implemented and initially qualified on 2026-10-28. Branch:
`feat/relational-layer-20261027`, based on main `afa89e0`. The original design
below was written before implementation. The requested library, selected
correctness/recovery gates and relational-engine comparisons are complete;
[results and remaining qualification limits](relational_layer_results.md)
include the measured performance cost. Changes are uncommitted for review.

## Existing capabilities and missing abstraction

The engine already provides durable atomic transactions, snapshots, point and
range access, column families, checksummed storage, and ordered key encodings.
`bench/workloads/relational_model.h` and `relational_operations.h` implement nine
order-processing tables and an order-by-customer index in benchmark code. Each
business operation explicitly encodes rows and maintains its index records.

That is a relational application over transactional KV. The missing M9 component
is a reusable library with a durable schema catalog, typed rows, automatic index
maintenance, constraints and reusable access paths. This implementation supplies
that component through `axiom::relational`, as a separate library over the public
DB/Transaction API. Existing KV operations and the frozen YCSB harness are unchanged.

The M9 scope in `production_readiness_plan.md` is an embedded relational storage
layer. SQL parsing, cost-based optimization and a SQL network server are subsequent
front ends. Native SQL comparator queries must implement the same business work;
all application-side lookup/join/encoding work in Axiom is measured.

## Public contract

- Durable table definitions: named columns, stable numeric table/index identifiers,
  column types, nullability, a non-null composite primary key, and secondary indexes.
- V1 column types: signed and unsigned 64-bit integers, finite binary64 numbers,
  booleans, UTF-8 text with binary collation, and binary bytes. NULL is an explicit
  value. Non-finite numbers and malformed text are rejected; fixed-precision decimal,
  locale collations and schema-changing column conversions need separate formats.
- Full-row Insert, Update, Upsert and Delete; primary-key Get/GetForUpdate/MultiGet;
  bounded forward/reverse primary and secondary-index cursors; explicit projections.
- Single/composite, unique/nonunique indexes and included columns. Unique indexes
  support explicit NULL-distinct semantics. Primary and non-null unique constraints
  are checked by the transaction protocol, including concurrent inserts.
- Transactions reuse the existing optimistic/pessimistic and snapshot/serializable
  options. The existing conservative serializable scan-conflict rule remains visible
  in the contract. No new claim of scalable predicate locking is made.
- Row and every affected index mutation commit in one atomic WAL-backed transaction.
  A successful sync commit has the existing engine durability guarantee. A failed
  durability barrier can have an uncertain outcome; it is never reported as rollback.
- A failed mutating statement makes its relational transaction uncommittable until
  rollback (or rollback to an explicit savepoint). Partial private index changes can
  therefore never leak into a successful commit. Missing reads remain normal results.
- Primary-key changes can be expressed as Delete plus Insert in the same transaction.
  Foreign-key actions, expression/partial indexes, deferred constraints and SQL DDL
  parsing are separate extensions, not implied capabilities of this initial API.

## Catalog and persisted representation

Catalog records live in an owned relational namespace and use engine transactions
and WAL durability. They contain an explicit catalog/codec version, monotonically
allocated identifiers, schemas, index states and backfill progress. Unknown versions,
invalid definitions and malformed rows fail with Status; they are not inferred.
Catalog serialization is cold work. Runtime schemas compile column ordinals and
key/projection layouts once and remain immutable for active transactions.

The data key is a namespace tag, stable table ID and an ordered primary tuple.
An index key is a separate tag, table ID, index ID and an ordered secondary tuple.
Nonunique entries append the primary tuple. A unique non-NULL entry uses the
secondary tuple alone and stores the primary key in its payload; this same key
is the uniqueness conflict point. NULL-distinct unique entries append the primary
tuple when any indexed value is NULL. Included columns occupy only the index value.

Schema-directed tuple encoding distinguishes NULL from present values. Integers
use sortable big-endian bytes with signed-order normalization; finite doubles use
the corresponding ordered IEEE representation with canonical zero. Variable bytes
use escaped terminators. A partial tuple is a prefix; prefix-successor bounds give
half-open scans without a materialized result set. NULL sorts first. Text uses binary
ordering, with the same explicit collation/order in comparator queries.

Row values carry a codec version, a null bitmap and typed fields; names and type
descriptions stay in the catalog. Decoders check lengths, type representation,
overflow and complete consumption. The format is independent of host endianness.
Indexes reference base rows by their real primary key, never a recycled run ID.

## Transaction and constraint protocol

At begin, a transaction captures the immutable published catalog and an engine
snapshot. Operations resolve table IDs in that catalog. Normal row operations hold
no schema lock while reading, encoding or computing.

Insert first tracks absence of the base primary key. Update/Delete track the old
row and derive old/new index images from it. Unique claims use GetForUpdate on the
actual unique key, including absence, before installation. Existing ownership by
another primary key is a constraint violation. Snapshot validation rejects a racing
claim; there is no process-wide uniqueness hash table or per-key side index.

Schema changes never block transactions. There is no schema reader/writer lock: a
transaction marks itself in flight (a per-thread striped counter in the current
epoch) only while it reads the published catalog and, at commit, from verifying
that every touched table still has the schema generation it captured through the
existing atomic commit. Schema changes serialize on their own mutex, which
transactions never take, durably publish the next catalog, swap the published
pointer, and, when a table generation changed, wait only for the commits already
in flight (a grace period); later commits see the new catalog. A transaction using
an obsolete schema aborts and can be retried; it cannot commit an unindexed row
after a new index begins receiving writes. A reader-preferring lock had let
continuous commits starve the exclusive side (READY waited up to 22 s under 32
synchronous updaters).

Savepoints preserve pending-write and failure-state semantics. Schemas cannot be
changed through raw writes exposed by this library. Table IDs are never reused.
The library owns its underlying DB; mixing raw writes into its namespace is outside
the API contract. TTL, merge operators and compaction filters that independently
change relational rows are rejected for the owned namespace.

## Query paths and resource bounds

Primary access reuses existing point reads and batched MultiGet. Cursors stream
through engine iterators, retaining only their current decoded row. They own their
bounds and schema references. An index-only projection decodes the index key and
included payload without fetching the base row. Non-covering access uses the same
snapshot/private-write view as the index iterator; later transaction writes must
not produce a mismatched base row. Cursor tests exercise this view explicitly.

The library adds work only when its API is used. There is no engine-global schema
lookup, new routing metadata or hook on ordinary KV operations. No database-sized
materialization is permitted for scans, validation or index builds. Public callers
can compose index-to-row MultiGet joins; their work counts in comparisons.

## Online indexes and recovery

1. Publish BUILDING and a new table generation in a small durable catalog
   transaction. Commits using an older generation are rejected. New writes maintain
   the building index, but query planning cannot select it.
2. Backfill primary keys in order with bounded transactions. Re-read each source
   row under transaction conflict tracking before deriving its current index image.
   A racing row update either precedes the read or conflicts; old images cannot be
   installed after a newer row version. Advance a durable cursor only with completed
   backfill work. Workspace limits derive from supplied/existing budgets, not an
   arbitrary fixed record count.
3. Reaching the end plus continuing foreground maintenance makes the index complete.
   Publish READY without changing the table generation: writes maintain a BUILDING
   index exactly as a READY one, so in-flight transactions stay valid and READY waits
   for none of them. Query transactions see either an unavailable BUILDING index or a
   complete READY index.
4. A duplicate encountered by a unique build reports failure and leaves a visible
   non-queryable state that can be dropped or resumed after correction. Partial
   output never becomes query-visible merely because a scan ended.
5. Reopen retains BUILDING state and progress. Resume continues the same idempotent
   protocol; it does not silently call an incomplete index READY. Drop first removes
   visibility and write maintenance, then reclaims the owned key range without
   reusing its identifier. Older snapshots retain their normal engine lifetime.

Required discriminating tests pause backfill while independent writes complete,
race an update/delete against a copied row, race unique claims, hold an old-schema
transaction across DDL, and crash after durable BUILDING/progress/READY boundaries.

## Implementation sequence

1. Add the public library, versioned codecs and catalog; round-trip, ordering and
   schema-reopen tests.
2. Add atomic CRUD and automatic indexes; deterministic constraint races and a
   seeded independent row/index model, including rollback and failed statements.
3. Add projections, covering/non-covering range cursors and MultiGet; test snapshots,
   bounds, binary/NULL/composite keys and cursor/private-write lifetimes.
4. Add online create/drop/resume and recovery qualification, with the held-operation
   concurrency checks above and no global foreground write serialization.
5. Add a separate relational comparison harness. Preserve the existing shared YCSB
   harness and all original relational business-operation definitions and baselines.
6. Qualify release and ASan/UBSan, the applicable existing regression gates, native SQL
   semantic comparisons and the established representative performance sequence.
   Report all failures, missing capabilities and measured regressions.

## Comparator and performance contract

The existing authorized contract is `bench/workloads/relational_comparison_contract.json`.
Its pre-WAL capability notes are historical; durable transactions and checksums now
exist. Use PostgreSQL first, then the Umbra/CedarDB family if full-scale access is
available, with SQLite as an additional embedded SQL semantic/concurrency reference.
Pin actual versions, isolation, durability and complete effective configuration.
Do not substitute a byte-key/value SQL table for native relational tables and joins.

The first representative workload remains the five existing order-processing
transactions: NewOrder, Payment, OrderStatus, Delivery and StockLevel. Preserve
999,561,142 initial physical entries (941,901,142 rows and 57,660,000 secondary
entries), 1,922 warehouses, 16 loaders, 96 mixed callers, the 45/43/4/4/4 mix,
600 seconds warmup and 1,800 seconds measurement, 128-byte nonempty payloads,
and all published business-operation and final-state checks. It is TPC-C-style,
not a compliant TPC-C result. The reusable layer must perform real automatic
maintenance; an adapter must not manually bypass it to match an old score.

The authoritative current Axiom profile is the completed checksum TX packet:
`/mnt/ebs-archive/axiom-page-checksums.20261027/tx/plan.json` and its adjacent profile
locks. Keep synchronous WAL, glibc/16 arenas, the 608 MiB pipeline, 32 shards,
8 flush workers, 4 compaction workers, 2 merge partitions, K=8, rolling bottom,
5% FPR, existing cache sharing and the original raw-storage profile. Do not copy
the larger A/E cache or pipeline settings into transactions.

Small correctness fixtures use a separately named profile and are not performance
evidence. Representative SQL settings and total-memory accounting must be recorded
before launch. The existing service has no hard memory cap; adding one or changing
an established setting requires explicit approval. Count SQL server/client memory
and OS page cache without double-counting shared mappings. Account for embedded
versus server/driver costs and the real storage paths. Never shrink a representative
dataset to fit a vendor's license or call unmatched-memory results a RUM win.

Execute serially under `/mnt/nvme1/.axiom-benchmark.lock`. Use tracked services,
record exact controller/native identities, preserve existing storage, and archive
evidence before retiring only the newly owned scratch. Build/test runs also use
the lock; never run `database_nowal_rotation`. Reuse the accepted checksum TX
baseline for native regressions, including load, per-class latency, conflicts,
CPU, total memory, routing/index bytes, I/O, cleanup and reopen. No speedup is an
acceptance requirement; correctness and honest comparison are mandatory.

## External semantic references

- PostgreSQL [index definitions and concurrent builds](https://www.postgresql.org/docs/current/sql-createindex.html):
  uniqueness, included columns and explicit NULL behavior inform comparator DDL.
- PostgreSQL [transaction isolation](https://www.postgresql.org/docs/current/transaction-iso.html):
  request the matching isolation explicitly rather than using a different default.
- SQLite [isolation](https://www.sqlite.org/isolation.html): its single-writer
  behavior must remain visible in concurrent comparisons.
- CedarDB [licensing](https://cedardb.com/docs/licensing/): verify the available
  edition's actual limits before selecting a full-scale arm.

## Completion evidence

Keep a machine-readable checkpoint under `bench/checkpoints/20261027-relational-layer/`
with current scope, completed gates, unresolved failures, immutable manifests,
active run identities and next executable action. Final delivery must include the
design, branch implementation, test results and actual cross-engine results or a
specific exhausted external blocker. Do not declare the broader relational task
complete after only codecs, a benchmark-shaped wrapper or one engine's unit tests.

## Implemented API and qualification (2026-10-27)

Link `axiom_relational` and include `axiom/relational.h`. This is an optional
library over the existing core; the core's KV implementation is unchanged.
`Transaction::MultiGet` and `MultiGetForUpdate` accept either one table or an
array of table IDs, preserving one native grouped read across a join or update
batch. A cursor projection containing only indexed, included and primary-key
columns is covering. A caller can project primary keys and pass them to MultiGet
to perform a batched index-to-row join.

The current implementation passed 25 selected release checks and the same 25
ASan/UBSan checks, including all four relational WAL/routing modes. Dedicated
tests cover schema corruption, unique-claim races, multi-table rollback,
optimistic and pessimistic transactions, serializable scans, online writes
during a held backfill, and abrupt exits at index publication boundaries.

The semantic comparison runs 1,262 commands per engine against PostgreSQL 18.6
and SQLite 3.46.1. The business-operation comparison checks 1,000 deterministic
transactions and every row in all nine tables against PostgreSQL and the
unchanged legacy operation definitions. It also runs 2,000 concurrent attempts
per engine, validates histories/balances/queues against committed totals, and
checks a PostgreSQL server restart. Both release and ASan/UBSan business checks
passed. These bounded fixtures establish correctness, not representative speed.

Representative execution uses the original unlimited service allowance for
both engines, with each server/client group and its filesystem cache measured
together. No new memory cap is applied. Different measured memory footprints
preclude an equal-memory performance claim. PostgreSQL uses its captured
defaults (including 128 MiB shared buffers), explicit REPEATABLE READ and
synchronous commits. Its functions execute native typed-table operations and
joins; its load uses native INSERT SELECT with automatic indexes. The Axiom
load batches complete row/index transactions using an encoded-byte envelope
derived from the existing WAL flush budget. It performs all constraint checks.
Load methods and load times are reported separately from mixed transactions.

The original 128-byte nonempty value comprised fields, a one-byte field count
and zero padding. Both new representations preserve those business fields and
that padding. The reusable Axiom row format additionally stores its primary
columns and codec metadata. Physical bytes therefore need measurement; a
128-byte payload setting does not imply identical on-disk row sizes. The
999,561,142 count refers to initial table/queue rows plus secondary entries,
excluding the small schema catalog and engine metadata.

Backfill runs on parallel builders over disjoint primary-key ranges (one
builder per hardware thread by default; `ResumeIndex` takes a `builders`
argument). The first resume reads the first and last row key in one snapshot,
splits that span into 16 ranges per builder over the eight key bytes after their
common prefix, and stores the plan durably beside the progress key. The ranges
partition the work only: together they always cover every row key, so split
quality changes balance, never which rows are indexed. Each range keeps its own
durable cursor ('C' plus the last copied key, or 'D' when done). A builder takes
the next unfinished range and commits one transaction per batch: it copies rows
in key order until the range's index writes reach the engine's WAL buffer
threshold (`axiom.wal-max-bytes`, 64 KiB in the recorded profile; at least one
row), then writes the range cursor and commits. Rows come from the batch snapshot
and are tracked for update exactly as `GetForUpdate` would, registered with one
batched `TrackForUpdate` call, so a racing row commit conflicts the batch, which
restarts from that range's cursor. A non-unique entry belongs to exactly one
tracked row, so it is published untracked (`PutUntracked`: no lock or validation
of its own); unique entries are read with `GetForUpdate`, so duplicates in
different ranges still conflict or fail the build. Batches do not wait for the
WAL: the WAL is durable as a prefix (replay stops at the first gap), so READY's
synchronous catalog commit makes every batch durable, and a crash before it loses
only a suffix of each range together with its cursor. READY is published only
after every range is done, at an unchanged table generation. Batches four and
sixteen times larger were measured and gave no idle gain and 3–11× more retries
under concurrent updates. Progress reports are serialized
and monotonic. Dropping the index point-deletes the progress key, plan and
range cursors (a `DeleteRange` over that small prefix made compaction throw
`route transfer has no involved entries` in the sanitizer build; that engine
behaviour is unchanged and recorded separately).

Measured on the 50M-row order_lines-shaped table (filesystem directory, no
foreground writes): one row per transaction built 1,226 rows/s; one batched
builder 234,356 rows/s; parallel builders 2,875,785 rows/s (17.4 s). At full
scale (576.6M order_lines rows, raw device, production profile) the idle build
took 220 s (2,615.5k rows/s) against 2,235 s for one builder; under the 96-client
mixed workload the online rebuild took 512.5 s while clients ran 54.8% below the
no-build baseline. See
`bench/checkpoints/20261031-index-build/RESULT.md` for the engine comparison.
SQL parsing/optimization, foreign keys and general schema migration remain
outside the recorded REL-1 through REL-5 scope.
