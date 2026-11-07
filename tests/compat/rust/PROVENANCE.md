Source: https://github.com/rust-rocksdb/rust-rocksdb
Commit: `46d7e4f10dd9f8dbb219893592a1cab9bdc109c6`
File: `librocksdb-sys/src/test.rs`, case `internal`.

`upstream_internal.rs` preserves the entire source, with only `#[test] fn internal`
replaced by `#[no_mangle] pub extern "C" fn axiom_rust_rocksdb_internal` so CMake
can link the case through a Rust static library. Its assertions and native
operations are unchanged. `lib.rs` supplies the small libc/opaque C ABI scaffold
without downloading a Cargo dependency graph. This is one exact case, not the
entire rust-rocksdb/librocksdb-sys suite. The upstream case leaves its options
and Get output allocated. Test-only ABI adapters retain those allocations and
the C driver explicitly destroys/frees them after the Rust body returns, so
leak checking remains enabled without changing the upstream case. The C driver
creates an explicit 8 MiB WAL-on Directory correctness fixture.
The scaffold's options-create declaration uses `link_name` to call the test-only
`axiom_test_rocksdb_options_create` adapter, which loads those recorded options.
The Get declaration similarly uses `link_name` for `axiom_test_rocksdb_get`,
which calls the production Get exactly once and returns its unchanged pointer.
The driver verifies both ownership adapters ran before releasing their results.
The upstream Rust body and all assertions are unchanged. This affects only the
test fixture; no shim production default or environment configuration hook is
added. The driver confines its temporary DB name with a process-local TMPDIR.

Compile with `rustc --edition=2021 --crate-type=staticlib lib.rs -o <archive>`,
then link `tests/test_rocksdb_c_rust.c`, that archive, `axiom_rocksdb_c`, `axiom_c` and their
normal native dependencies through CMake. The root coordinator owns execution.
