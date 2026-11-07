Source: https://github.com/linxGnu/grocksdb
Commit: `7011ee061b9802a0a82dca28385bcda22c9c7566`
License: MIT, copied in `LICENSE`.

Selected exact cases from `write_batch_test.go`:

- `TestWriteBatch`: Put/Delete, atomic Write, reads, Clear and DeleteRange.
- `TestWriteBatchIterator`: original Go decoder reads the shim's actual RocksDB
  WriteBatch encoding; this is not a translated C assertion.
- `TestDecodeVarint_ISSUE131`: the complete malformed-varint regression table.

Their function bodies are copied verbatim. Reachable binding methods in the
`*_subset.go` files are also copied verbatim; `selected_symbols.json` records
source names and SHA-256 of each exact function body. `util.go` is the complete
upstream file. `slice_subset.go` preserves upstream Slice/Slices definitions and
methods, omitting unrelated pinnable/optimized slice types. The pure Go batch
record definitions and decoder are copied from `type WriteBatchRecordType`
through the end of `write_batch.go`. DB, read/write options and batch structs
retain the upstream fields used by those methods. The Options scaffold keeps
only its C handle; unrelated callback/cache/env ownership fields are omitted.

The database-fixture adaptation is `fixture.go`'s `newTestDB`: it records and
loads an explicit small WAL-on Axiom Directory configuration, in place of the
upstream helper's RocksDB rate-limiter/compression/manual-compaction setup.
No selected assertion is removed, weakened or rewritten. Run with `-parallel 1`
to keep these fixtures serialized. The full grocksdb package and unselected
cases are not claimed compatible; see `docs/rocksdb_c_compatibility.md`.

The pinned `TestWriteBatch` body omits destruction of its read and write options.
`fixture_ownership.c` supplies test-only linker wrappers for those two option
types, tracking creation and explicit destruction without altering the selected
binding methods. After all upstream tests and deferred closes finish, `TestMain`
releases their remaining native handles and checks the expected one-read/one-write
ownership pattern. This makes the fixture leak-clean without suppressing native
leak reports or rewriting the upstream assertions. The original bodies and
`selected_symbols.json` hashes remain unchanged.

The module pins the original assertion-library version and checksums. Set
`CGO_CFLAGS` to include this repository's `include/compat` and `include`, and
`CGO_LDFLAGS` to the CMake-built `axiom_rocksdb_c`, `axiom_c`, `axiom_core` and
normal transitive native libraries, then run `go test -count=1 -parallel=1`.
The root coordinator owns builds and execution.
