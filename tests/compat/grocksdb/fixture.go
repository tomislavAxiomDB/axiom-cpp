package grocksdb

/*
#cgo LDFLAGS: -Wl,--wrap=rocksdb_readoptions_create -Wl,--wrap=rocksdb_readoptions_destroy -Wl,--wrap=rocksdb_writeoptions_create -Wl,--wrap=rocksdb_writeoptions_destroy
#include <stdlib.h>
#include "rocksdb/c.h"
#include "axiom/c.h"
void axiom_grocksdb_release_fixture_options(size_t* reads, size_t* writes);
static axiom_status_t axiom_grocksdb_fixture(const char* path) {
    axiom_options_t* options = NULL;
    axiom_db_t* db = NULL;
    axiom_status_t status = {0};
#define CHECK_NATIVE(call) do { status = (call); if (status.code) goto done; } while (0)
    CHECK_NATIVE(axiom_options_create(&options));
    CHECK_NATIVE(axiom_options_set_memory_budget_bytes(options, 8u << 20));
    CHECK_NATIVE(axiom_options_set_memtable_shards(options, 2));
    CHECK_NATIVE(axiom_options_set_adaptive_memtable_shards(options, 0));
    CHECK_NATIVE(axiom_options_set_memtable_bytes(options, 256u << 10));
    CHECK_NATIVE(axiom_options_set_flush_threads(options, 2));
    CHECK_NATIVE(axiom_options_set_compaction_threads(options, 2));
    CHECK_NATIVE(axiom_options_set_k_l0(options, 2));
    CHECK_NATIVE(axiom_options_set_k_general(options, 2));
    CHECK_NATIVE(axiom_options_set_routing_bits(options, 12));
    CHECK_NATIVE(axiom_open(options, path, &db));
    CHECK_NATIVE(axiom_close(db));
done:
    axiom_destroy(db);
    axiom_options_destroy(options);
    return status;
#undef CHECK_NATIVE
}
*/
import "C"
import (
    "path/filepath"
    "testing"
    "unsafe"
)

// Bounded WAL-on Directory fixture. All selected
// test assertions and reachable binding method bodies remain upstream verbatim.
func newTestDB(t *testing.T, applyOpts func(opts *Options)) *DB {
    t.Helper()
    config := C.CString(filepath.Join(t.TempDir(), "configuration"))
    defer C.free(unsafe.Pointer(config))
    status := C.axiom_grocksdb_fixture(config)
    if status.code != 0 { t.Fatalf("native fixture: %s", C.GoString(&status.message[0])) }
    opts := NewDefaultOptions()
    if opts == nil || opts.c == nil { t.Fatal("options allocation failed") }
    t.Cleanup(func() { C.rocksdb_options_destroy(opts.c) })
    var cErr *C.char
    C.axiom_rocksdb_options_load(opts.c, config, &cErr)
    if err := fromCError(cErr); err != nil { t.Fatal(err) }
    opts.SetCreateIfMissing(true)
    if applyOpts != nil { applyOpts(opts) }
    db, err := OpenDb(opts, filepath.Join(t.TempDir(), "database"))
    if err != nil { t.Fatal(err) }
    return db
}

func releaseFixtureOptions() (uint64, uint64) {
    var reads, writes C.size_t
    C.axiom_grocksdb_release_fixture_options(&reads, &writes)
    return uint64(reads), uint64(writes)
}
