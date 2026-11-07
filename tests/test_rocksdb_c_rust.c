#define _XOPEN_SOURCE 700
#include "compat/rocksdb/c.h"
#include "axiom/c.h"
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void axiom_rust_rocksdb_internal(void);
static char configuration[160];
/* The pinned upstream case does not destroy these two allocations. Its ABI
 * adapters retain ownership until the unchanged Rust body has returned. */
static rocksdb_options_t* upstream_options;
static char* upstream_get_value;
static void ok(axiom_status_t status) {
    if (status.code) { fprintf(stderr, "FAIL Rust fixture %u %s\n", status.code, status.message); exit(1); }
}
/* Test-only ABI fixture adapter. The actual upstream Rust body is unchanged. */
rocksdb_options_t* axiom_test_rocksdb_options_create(void) {
    if (upstream_options) { fprintf(stderr, "FAIL Rust fixture repeated options allocation\n"); abort(); }
    rocksdb_options_t* options = rocksdb_options_create();
    char* error = NULL;
    if (!options) return NULL;
    axiom_rocksdb_options_load(options, configuration, &error);
    if (error) { fprintf(stderr, "FAIL Rust fixture options %s\n", error); rocksdb_free(error); rocksdb_options_destroy(options); return NULL; }
    upstream_options = options;
    return options;
}
char* axiom_test_rocksdb_get(rocksdb_t* db, const rocksdb_readoptions_t* options,
                            const char* key, size_t key_size, size_t* value_size, char** error) {
    if (upstream_get_value) { fprintf(stderr, "FAIL Rust fixture repeated Get allocation\n"); abort(); }
    upstream_get_value = rocksdb_get(db, options, key, key_size, value_size, error);
    return upstream_get_value;
}
static int remove_entry(const char* path, const struct stat* info, int type, struct FTW* state) {
    (void)info; (void)type; (void)state; return remove(path);
}
int main(void) {
    char root[] = "/tmp/axiom-rocksdb-rust-XXXXXX";
    axiom_options_t* options = NULL; axiom_db_t* db = NULL;
    if (!mkdtemp(root) || setenv("TMPDIR", root, 1)) return 1;
    snprintf(configuration, sizeof(configuration), "%s/configuration", root);
    ok(axiom_options_create(&options));
    ok(axiom_options_set_memory_budget_bytes(options, 8u << 20));
    ok(axiom_options_set_memtable_shards(options, 2)); ok(axiom_options_set_adaptive_memtable_shards(options, 0));
    ok(axiom_options_set_memtable_bytes(options, 256u << 10)); ok(axiom_options_set_flush_threads(options, 2));
    ok(axiom_options_set_compaction_threads(options, 2)); ok(axiom_options_set_k_l0(options, 2));
    ok(axiom_options_set_k_general(options, 2)); ok(axiom_options_set_routing_bits(options, 12));
    ok(axiom_open(options, configuration, &db)); ok(axiom_close(db)); axiom_destroy(db); axiom_options_destroy(options);
    axiom_rust_rocksdb_internal();
    if (!upstream_options || !upstream_get_value) {
        fprintf(stderr, "FAIL Rust fixture did not exercise both allocation adapters\n"); abort();
    }
    rocksdb_free(upstream_get_value); upstream_get_value = NULL;
    rocksdb_options_destroy(upstream_options); upstream_options = NULL;
    if (nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS)) return 1;
    puts("PASS pinned librocksdb-sys src/test.rs::internal with bounded WAL-on fixture");
    return 0;
}
