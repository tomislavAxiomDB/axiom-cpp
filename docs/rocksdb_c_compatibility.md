# RocksDB C compatibility subset

`axiom_rocksdb_c` is a separate library implementing the symbols declared by
`include/compat/rocksdb/c.h` through Axiom's public native key/value facade.
Add `include/compat` as the selected include root for `<rocksdb/c.h>`. Do not
link this library and RocksDB into the same process: their exported symbol
names overlap. Existing RocksDB database, SST, backup and OPTIONS files are not
Axiom files and are not readable through this shim.

This is a scoped API-3 implementation. It does not claim that an unmodified
complete rust-rocksdb or grocksdb package can link. The exact selected upstream
cases, fixture adaptations and gaps are recorded below. All new engine options
preserve native defaults; RocksDB create-if-missing defaults to false, as its
callers expect. `axiom_rocksdb_options_load` explicitly loads an existing Axiom
OPTIONS file when an application needs its recorded configuration. There is no
implicit memory, allocator, worker, routing, compaction or storage retuning.

## Implemented behavior

- Open/close, owned column-family handles, create/drop, opening all named
  families (plain Open rejects existing nondefault families), point Get/Put/Delete/Merge, range deletion, consistent MultiGet and
  owned pinnable values. Merge reports native NotSupported when no operator is
  registered; this subset does not register RocksDB merge callbacks.
- Copied snapshot registrations, bounded forward/reverse iteration, iterator
  status and refresh, and iterators created at one common snapshot.
- Database-independent atomic WriteBatch, named-family operations, clear,
  savepoints, visitors, serialization and validated deserialization.
- Synchronous WAL prefix barriers, Flush, manual range compaction, checkpoints,
  selected properties, and guarded Directory database destruction.

Errors follow RocksDB's `char** errptr` convention: success leaves the previous
pointer unchanged; failure frees/replaces it with a malloc-owned string. Initialize
it to NULL, free with `rocksdb_free`, and clear it before a subsequent operation
when desired. MultiGet is different: every value/length/error array element is
an output and is initialized without reading or freeing its previous bits.
Free previous owned results before reusing those arrays; initial zeroing is not
required. Returned Get values, CF names and property strings are malloc-owned.
A missing Get returns NULL with no new error and length zero. A present empty
value returns a non-NULL allocation with length zero. Iterator values borrow
until reposition/destruction. Pinnable values own copied bytes; no zero-copy or
cache-pinning performance guarantee is made.

Close/destruction must be externally synchronized with all calls and child
handles. Iterators and CF handles retain storage lifetime but lose operation
authority after close. Snapshot release requires its originating DB handle to
remain alive, as expected by the RocksDB release signature. Batches with CF
handles retain native DB identity, reject cross-DB families, and survive CF
handle destruction. Serialized batches are explicit data transfers: numeric
family ids are interpreted in their destination database.

WriteBatch data uses the actual RocksDB 12-byte header and varint record format
for Put, Delete, Merge, DeleteRange and their CF variants. It does not return
Axiom's unrelated native encoding. Import validates the declared record count,
all lengths, range ordering, supported tags and trailing bytes before accepting
any program. The serialized sequence field is ignored when importing a batch for
a new write. Unsupported WAL/log-data/transaction/blob/timestamp records fail;
none are silently dropped. Void append/visitor failures poison the batch until
Clear or rollback to a saved program. Write rejects a poisoned batch atomically;
`axiom_rocksdb_writebatch_get_error` exposes the failure before a write.

Unknown properties return NULL or -1. Supported RocksDB aliases are
`rocksdb.num-immutable-mem-table`, `rocksdb.num-snapshots`, and `rocksdb.stats`;
the last returns Axiom's JSON statistics, not RocksDB's textual statistics format.
Existing `axiom.*` properties are also available. These properties are DB-wide
when called through `_cf` functions. Snapshot sequence values use Axiom's
exclusive boundary minus one; Axiom publishes a batch at one atomic sequence,
so applications must not assume RocksDB's per-record sequence allocation.

Each shim-opened Directory holds an advisory flock on the directory itself,
including across processes using this shim. This does not coordinate with
native API callers that do not take that lock. Do not open/destroy the same
path simultaneously through the two interfaces. DestroyDB rejects open shim
handles, raw/file paths, unidentified directories, symlinks, subdirectories and
unrecognized directory entries before removing anything. It verifies recorded
Axiom options. Close all native users before DestroyDB. It can return an error
instead of deleting unfamiliar recovery artifacts; inspect those explicitly.

## Options and semantic differences

M8 requires options with no Axiom meaning to be accepted and ignored with a
logged warning. The implemented ignored setters print
`[axiom-rocksdb-compat] ignored option ...; native configuration preserved` to
stderr: compression, write-buffer sizing, max-open-files, increased parallelism,
level-style optimization, background-job count, write-buffer count, paranoid
checks, verify-checksums, fill-cache and total-order seek. Native validation and
checksums remain active. This is not a promise that their getters, unrelated
RocksDB option families or performance effects are implemented.

Create-if-missing, error-if-exists, create-missing-column-families, sync and
no-slowdown have concrete native mappings. Read bounds and snapshot registration
are copied. Prefix-same-as-start uses Axiom's complete seek target as the prefix;
custom prefix extractors are outside this subset. Per-write disable-WAL,
ignore-missing-column-families, tailing reads, restricted read tiers and ignored
range deletions are semantic requests: operations return NotSupported instead
of silently changing their meaning.

Flush is synchronous, including `wait=false` (which logs a warning). FlushCF
flushes the shared native database and logs the wider scope. FlushWAL provides
a durable native prefix barrier even when `sync=false`, with a warning.
Checkpoint's nonzero log-size-for-flush optimization logs a warning; native
consistent capture is preserved. An iterator with an explicit snapshot cannot
Refresh; the common snapshot created by CreateIterators has the same limitation.
Native compaction may expand work to cohort boundaries. Native compaction
errors are logged because RocksDB's basic void-returning compact function has
no error output. Close likewise logs native shutdown failures; use the native
Axiom C API when the application needs an explicit close status.

## Pinned upstream qualification subset

The source inputs are pinned and included locally with licenses and provenance.
A test being listed here identifies the qualification target, not its execution
result; use the actual build/test report for pass/fail evidence.

| Input | Exact selected cases | Harness boundary |
| --- | --- | --- |
| rust-rocksdb `46d7e4f10dd9f8dbb219893592a1cab9bdc109c6` | `librocksdb-sys/src/test.rs::internal` | Entire test source preserved; only its test annotation/exported entry point changes for CMake static linking. Minimal dependency-free ABI scaffold redirects options-create to a small recorded WAL-on fixture and tracks its Options/Get allocations for cleanup after the case returns. |
| grocksdb `7011ee061b9802a0a82dca28385bcda22c9c7566` | `TestWriteBatch`, `TestWriteBatchIterator`, `TestDecodeVarint_ISSUE131` | Exact test bodies and reachable binding methods/Go decoder. Only `newTestDB` is replaced by a small WAL-on recorded-options fixture. |
| Axiom C regression | `tests/test_rocksdb_c.c` | Independent coverage of empty/binary/missing values, error ownership, CF and snapshot identity, MultiGet, iteration, wire bytes, savepoints, poisoned batches, checkpoints, directory safety and explicit unsupported behavior. This is not labeled an upstream language-suite pass. |

The Go module keeps an exact-function SHA-256 manifest in
`tests/compat/grocksdb/selected_symbols.json`. The type scaffold omits unrelated
Options callback/cache/env fields. Test assertions are not rewritten or removed.
The root runner serializes these tests; Go uses `-parallel=1`. The upstream Rust
case remains unchanged. Its test-only ABI adapters retain the Options/Get
allocations that the case leaves unfreed, then the C driver releases them after
the case returns; leak checking remains enabled. Both language harnesses
explicitly load small correctness configurations; shim production defaults are preserved.

## Gaps and reasons

| Gap or unselected upstream cases | Reason and observable behavior |
| --- | --- |
| Full librocksdb-sys `ffi.rs`; complete Rust/Go binding packages | They reference many additional C symbols, environments, callback and option families. Only this header's declared subset is linkable; no generic success stubs fill missing symbols. |
| Go `TestColumnFamilyOpen`, `TestColumnFamilyCreateDrop` | Require offline ListColumnFamilies while a DB is open. The native public facade has no read-only directory metadata listing; the shim returns NotSupported instead of opening a second writer or parsing private storage metadata. |
| Go `TestDBCRUD` in full | Includes newer optimized `GetPinnedV2`/`GetPinnedCFV2` ABI handles beyond the portable pinnable API. Traditional CRUD/pinnable behavior is covered by the separate C regression; the full upstream case is not claimed. |
| Go `TestDBMultiGet` in full | Also calls WaitForCompact options/barrier, which has no equivalent native public barrier in this subset. MultiGet itself uses one native snapshot and is covered by C regression. |
| Go `TestWriteBatchWithParams` | Reserved bytes/protection bytes/default timestamp size have no implemented batch policy mapping. The entry point is absent, not a false success. |
| Read-only/secondary opens and automatic repair | Native public facade cannot provide these guarantees. Declared entry points return NotSupported. |
| RocksDB TransactionDB/optimistic transaction wrappers | Different handle/option/ownership surface; not exported by this subset. Native Axiom C transactions are fully available through `axiom/c.h`. |
| RocksDB merge/filter/comparator/prefix callbacks, env/cache/table options | Lifetime, comparator and format contracts need explicit adapters; entry points are absent. This subset keeps native bytewise ordering and does not infer callback compatibility. |
| RocksDB SST writer/ingest, backup repository, TTL APIs | Their file formats and TTL behavior differ from Axiom. Use explicit native Axiom C functions and formats. |
| Tailing, WAL iteration/log-data, timestamps/blob/indexed batches | Native semantic or wire-format support is missing. Missing symbols are explicit gaps; imported unsupported batch tags return NotSupported. |
| Most option getters and RocksDB-specific properties/statistics | There is no truthful native value for them. Unimplemented setters/getters are absent; unknown properties return unknown, never fabricated zero values. |

These gaps are separate from the native C API completion. Broad language-binding
support requires choosing additional concrete cases, adding their adapters and
running those exact assertions before expanding the compatibility claim.

## Verification record

On 2026-11-04 the frozen compatibility gate passed all seven CTest targets:
four native C API targets, `rocksdb_c` (including the MultiGet output-pointer
initialization regression), `rocksdb_c_rust`, and `rocksdb_c_go`. The latter two
executed exactly the selected upstream cases listed above, with the documented
fixture adapters. The three Go case bodies and the one Rust case body passed;
the full upstream packages and excluded cases remain gaps.

Evidence: `/mnt/nvme1/axiom-production-continuation-20261104/compat-fixed-status.json`
and `compat-fixed-tests.log`. The qualified source is preserved in
`qualified-source-compat` with `source-compat-manifest.json` in that directory.
This is functional compatibility evidence; it does not establish representative
benchmark parity, durability beyond the native contract, or all-suite ecosystem
compatibility.
