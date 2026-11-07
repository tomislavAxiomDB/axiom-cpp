#define _XOPEN_SOURCE 700
#include "compat/rocksdb/c.h"
#include "axiom/c.h"
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void require(int ok, const char* why) { if (!ok) { fprintf(stderr, "FAIL %s\n", why); exit(1); } }
static void native_ok(axiom_status_t status) { if (status.code) { fprintf(stderr, "FAIL native %u %s\n", status.code, status.message); exit(1); } }
static void no_error(char** error) { if (*error) { fprintf(stderr, "FAIL %s\n", *error); exit(1); } }
static void error_is(char** error, const char* code) { require(*error && strstr(*error, code), "wrong/missing compatibility error"); rocksdb_free(*error); *error = NULL; }
static void get(rocksdb_t* db, rocksdb_readoptions_t* reads, rocksdb_column_family_handle_t* family, const char* key, const char* expected) {
    char* error = NULL; size_t size = 99; char* result = rocksdb_get_cf(db, reads, family, key, strlen(key), &size, &error);
    no_error(&error); require(expected ? result != NULL && size == strlen(expected) && (!size || !memcmp(result, expected, size)) : result == NULL && size == 0, "Get result mismatch"); rocksdb_free(result);
}
static int remove_entry(const char* path, const struct stat* st, int type, struct FTW* state) { (void)st; (void)type; (void)state; return remove(path); }
static void configuration(const char* path) {
    axiom_options_t* options = NULL; axiom_db_t* db = NULL; native_ok(axiom_options_create(&options));
    /* Explicit small WAL-on correctness fixture, independent of benchmarks. */
    native_ok(axiom_options_set_memory_budget_bytes(options, 8u << 20)); native_ok(axiom_options_set_memtable_shards(options, 2));
    native_ok(axiom_options_set_adaptive_memtable_shards(options, 0)); native_ok(axiom_options_set_memtable_bytes(options, 256u << 10));
    native_ok(axiom_options_set_flush_threads(options, 2)); native_ok(axiom_options_set_compaction_threads(options, 2));
    native_ok(axiom_options_set_k_l0(options, 2)); native_ok(axiom_options_set_k_general(options, 2)); native_ok(axiom_options_set_routing_bits(options, 12));
    native_ok(axiom_open(options, path, &db)); native_ok(axiom_close(db)); axiom_destroy(db); axiom_options_destroy(options);
}
static void visit_put(void* context, const char* key, size_t key_size, const char* value, size_t value_size) {
    size_t* count = context; require(key_size == 1 && value_size == 1 && key[0] == 'k' && value[0] == 'v', "batch visitor bytes"); ++*count;
}
static void visit_delete(void* context, const char* key, size_t size) { (void)context; (void)key; (void)size; require(0, "unexpected batch delete"); }
int main(void) {
    char root[] = "/tmp/axiom-rocksdb-c-XXXXXX", path[128], second_path[128], checkpoint_path[128], config[128]; char* error = NULL;
    rocksdb_options_t *options, *copied; rocksdb_writeoptions_t* writes; rocksdb_readoptions_t* reads;
    rocksdb_t *db, *second, *copy; rocksdb_column_family_handle_t *family, *default_family, *foreign;
    rocksdb_iterator_t* iterator; rocksdb_writebatch_t *batch, *decoded; size_t size = 0;
    require(mkdtemp(root) != NULL, "mkdtemp"); snprintf(path, sizeof(path), "%s/db", root); snprintf(second_path, sizeof(second_path), "%s/second", root);
    snprintf(checkpoint_path, sizeof(checkpoint_path), "%s/checkpoint", root); snprintf(config, sizeof(config), "%s/config", root); configuration(config);
    options = rocksdb_options_create(); require(options != NULL, "options create");
    db = rocksdb_open(options, path, &error); require(db == NULL, "RocksDB create_if_missing default changed"); require(error != NULL, "missing DB had no error"); rocksdb_free(error); error = NULL;
    axiom_rocksdb_options_load(options, config, &error); no_error(&error); rocksdb_options_set_create_if_missing(options, 1);
    rocksdb_options_set_compression(options, rocksdb_lz4_compression); rocksdb_options_set_max_open_files(options, 4);
    copied = rocksdb_options_create_copy(options); require(copied != NULL, "options copy"); rocksdb_options_destroy(options); options = copied;
    db = rocksdb_open(options, path, &error); no_error(&error); require(db != NULL, "open");
    copy = rocksdb_open(options, path, &error); require(copy == NULL, "concurrent same-directory shim open"); error_is(&error, "Busy");
    rocksdb_destroy_db(options, path, &error); error_is(&error, "Busy");
    second = rocksdb_open(options, second_path, &error); no_error(&error);
    writes = rocksdb_writeoptions_create(); reads = rocksdb_readoptions_create(); require(writes && reads, "read/write options");
    rocksdb_writeoptions_set_sync(writes, 1); require(rocksdb_writeoptions_get_sync(writes) == 1, "sync option");
    rocksdb_put(db, writes, "hello", 5, "", 0, &error); no_error(&error); get(db, reads, NULL, "hello", ""); get(db, reads, NULL, "missing", NULL);
    rocksdb_put(db, writes, "hello", 5, "world", 5, &error); no_error(&error); get(db, reads, NULL, "hello", "world");
    { rocksdb_pinnableslice_t* pinned = rocksdb_get_pinned(db, reads, "hello", 5, &error); no_error(&error);
      const char* bytes = rocksdb_pinnableslice_value(pinned, &size); require(size == 5 && !memcmp(bytes, "world", 5), "pinned value"); rocksdb_pinnableslice_destroy(pinned);
      pinned = rocksdb_get_pinned(db, reads, "missing", 7, &error); no_error(&error); require(!pinned, "missing pinned value"); }
    { const char key[] = {'k', 0, 'y'}, value[] = {'v', 0, 'l'}; char* result;
      rocksdb_put(db, writes, key, 3, value, 3, &error); no_error(&error); result = rocksdb_get(db, reads, key, 3, &size, &error);
      no_error(&error); require(size == 3 && !memcmp(result, value, size), "binary bytes changed"); rocksdb_free(result); }
    default_family = rocksdb_get_default_column_family_handle(db); foreign = rocksdb_get_default_column_family_handle(second);
    family = rocksdb_create_column_family(db, options, "guide", &error); no_error(&error); require(family && default_family && foreign, "CF handles");
    require(rocksdb_column_family_handle_get_id(default_family) == 0 && rocksdb_column_family_handle_get_id(family) != 0, "CF identity");
    { char* name = rocksdb_column_family_handle_get_name(family, &size); require(size == 5 && !memcmp(name, "guide", 5), "CF name"); rocksdb_free(name); }
    rocksdb_put_cf(db, writes, family, "hello", 5, "family", 6, &error); no_error(&error); get(db, reads, family, "hello", "family");
    { const char* keys[] = {"hello", "missing", "hello", "hello"}; size_t lengths[] = {5, 7, 5, 5}, sizes[4] = {0};
      char sentinel[] = "not malloc-owned";
      char* values[4] = {sentinel, sentinel, sentinel, sentinel}; char* errors[4] = {sentinel, sentinel, sentinel, sentinel};
      const rocksdb_column_family_handle_t* families[] = {default_family, NULL, family, foreign};
      rocksdb_multi_get_cf(db, reads, families, 4, keys, lengths, values, sizes, errors);
      require(!errors[0] && sizes[0] == 5 && !memcmp(values[0], "world", 5), "MultiGet default"); require(!errors[1] && !values[1] && !sizes[1], "MultiGet missing");
      require(!errors[2] && sizes[2] == 6 && !memcmp(values[2], "family", 6), "MultiGet CF"); error_is(&errors[3], "InvalidArgument");
      for (size_t i = 0; i < 4; ++i) rocksdb_free(values[i]); }
    { const rocksdb_snapshot_t* snapshot = rocksdb_create_snapshot(db); require(snapshot != NULL, "snapshot");
      rocksdb_readoptions_set_snapshot(reads, snapshot); rocksdb_release_snapshot(db, snapshot);
      rocksdb_put(db, writes, "hello", 5, "later", 5, &error); no_error(&error); get(db, reads, NULL, "hello", "world");
      rocksdb_readoptions_set_snapshot(reads, NULL); get(db, reads, NULL, "hello", "later"); }
    rocksdb_put(db, writes, "a", 1, "a", 1, &error); rocksdb_put(db, writes, "b", 1, "b", 1, &error); rocksdb_put(db, writes, "c", 1, "c", 1, &error); no_error(&error);
    rocksdb_readoptions_set_iterate_lower_bound(reads, "a", 1); rocksdb_readoptions_set_iterate_upper_bound(reads, "d", 1);
    iterator = rocksdb_create_iterator(db, reads); require(iterator != NULL, "iterator");
    rocksdb_readoptions_set_iterate_lower_bound(reads, NULL, 0); rocksdb_readoptions_set_iterate_upper_bound(reads, NULL, 0);
    { size_t count = 0; for (rocksdb_iter_seek_to_first(iterator); rocksdb_iter_valid(iterator); rocksdb_iter_next(iterator)) {
        const char* key = rocksdb_iter_key(iterator, &size); require(size == 1 && key[0] == (char)('a' + count), "iterator key order/bounds"); ++count; }
      rocksdb_iter_get_error(iterator, &error); no_error(&error); require(count == 3, "iterator range count"); }
    rocksdb_iter_seek_for_prev(iterator, "b", 1); require(rocksdb_iter_valid(iterator), "reverse seek");
    rocksdb_iter_prev(iterator); require(rocksdb_iter_key(iterator, &size)[0] == 'a', "reverse next");
    rocksdb_iter_refresh(iterator, &error); no_error(&error); rocksdb_iter_seek_to_last(iterator); require(rocksdb_iter_key(iterator, &size)[0] == 'c', "refresh lost owned bounds"); rocksdb_iter_destroy(iterator);
    batch = rocksdb_writebatch_create(); require(batch != NULL, "batch"); rocksdb_writebatch_put(batch, "k", 1, "v", 1);
    { const unsigned char wanted[] = {0,0,0,0,0,0,0,0,1,0,0,0,1,1,'k',1,'v'};
      const char* encoded = rocksdb_writebatch_data(batch, &size); require(size == sizeof(wanted) && !memcmp(encoded, wanted, size), "RocksDB batch wire format");
      decoded = rocksdb_writebatch_create_from(encoded, size); require(decoded != NULL, "batch decode"); }
    { size_t count = 0; rocksdb_writebatch_iterate(decoded, &count, visit_put, visit_delete); require(count == 1, "visitor count"); }
    rocksdb_writebatch_destroy(batch); rocksdb_write(db, writes, decoded, &error); no_error(&error); get(db, reads, NULL, "k", "v");
    rocksdb_writebatch_clear(decoded); rocksdb_writebatch_put_cf(decoded, family, "batch", 5, "family", 6); rocksdb_writebatch_delete(decoded, "hello", 5);
    rocksdb_writebatch_set_save_point(decoded); rocksdb_writebatch_put(decoded, "extra", 5, "bad", 3); rocksdb_writebatch_rollback_to_save_point(decoded, &error); no_error(&error);
    require(rocksdb_writebatch_count(decoded) == 2, "savepoint count"); rocksdb_write(db, writes, decoded, &error); no_error(&error); get(db, reads, family, "batch", "family"); get(db, reads, NULL, "hello", NULL);
    rocksdb_writebatch_clear(decoded); rocksdb_writebatch_put(decoded, "poison", 6, "bad", 3); rocksdb_writebatch_put(decoded, NULL, 1, "bad", 3);
    rocksdb_write(db, writes, decoded, &error); error_is(&error, "InvalidArgument"); get(db, reads, NULL, "poison", NULL); rocksdb_writebatch_destroy(decoded);
    decoded = rocksdb_writebatch_create_from("bad", 3); axiom_rocksdb_writebatch_get_error(decoded, &error); error_is(&error, "Corruption"); rocksdb_writebatch_destroy(decoded);
    error = strdup("previous error"); { char* previous = error; rocksdb_put(db, writes, "ok", 2, "ok", 2, &error); require(error == previous, "successful operation cleared old error"); rocksdb_free(error); error = NULL; }
    rocksdb_writeoptions_disable_WAL(writes, 1); rocksdb_put(db, writes, "no-wal", 6, "bad", 3, &error); error_is(&error, "NotSupported"); rocksdb_writeoptions_disable_WAL(writes, 0); get(db, reads, NULL, "no-wal", NULL);
    rocksdb_readoptions_set_tailing(reads, 1); { char* result = rocksdb_get(db, reads, "ok", 2, &size, &error); require(!result, "tailing silently accepted"); error_is(&error, "NotSupported"); } rocksdb_readoptions_set_tailing(reads, 0);
    { uint64_t count = 1; require(rocksdb_property_int(db, "rocksdb.num-immutable-mem-table", &count) == 0, "property mapping"); char* text = rocksdb_property_value(db, "rocksdb.stats"); require(text && text[0] == '{', "stats JSON mapping"); rocksdb_free(text); }
    rocksdb_flush_wal(db, 1, &error); no_error(&error);
    { rocksdb_checkpoint_t* checkpoint = rocksdb_checkpoint_object_create(db, &error); no_error(&error); rocksdb_checkpoint_create(checkpoint, checkpoint_path, 0, &error); no_error(&error); rocksdb_checkpoint_object_destroy(checkpoint); }
    copy = rocksdb_open(options, checkpoint_path, &error); require(copy == NULL, "plain open omitted existing families"); error_is(&error, "InvalidArgument");
    { const char* names[] = {"default", "guide"}; const rocksdb_options_t* cf_options[] = {options, options}; rocksdb_column_family_handle_t* handles[2] = {0};
      copy = rocksdb_open_column_families(options, checkpoint_path, 2, names, cf_options, handles, &error); no_error(&error);
      get(copy, reads, NULL, "ok", "ok"); rocksdb_column_family_handle_destroy(handles[0]); rocksdb_column_family_handle_destroy(handles[1]); rocksdb_close(copy); }
    copy = rocksdb_open_for_read_only(options, path, 0, &error); require(!copy, "unsupported readonly"); error_is(&error, "NotSupported");
    iterator = rocksdb_create_iterator(db, reads); rocksdb_column_family_handle_destroy(family); rocksdb_column_family_handle_destroy(default_family);
    rocksdb_close(db); rocksdb_iter_seek_to_first(iterator); require(!rocksdb_iter_valid(iterator), "closed iterator retained authority"); rocksdb_iter_get_error(iterator, &error); error_is(&error, "ShutdownInProgress"); rocksdb_iter_destroy(iterator);
    { const char* names[] = {"default", "guide"}; const rocksdb_options_t* cf_options[] = {options, options}; rocksdb_column_family_handle_t* handles[2] = {0};
      db = rocksdb_open_column_families(options, path, 2, names, cf_options, handles, &error); no_error(&error); require(db && handles[0] && handles[1], "CF reopen");
      get(db, reads, handles[1], "batch", "family"); rocksdb_drop_column_family(db, handles[1], &error); no_error(&error);
      rocksdb_column_family_handle_destroy(handles[0]); rocksdb_column_family_handle_destroy(handles[1]); rocksdb_close(db); }
    rocksdb_column_family_handle_destroy(foreign); rocksdb_close(second); rocksdb_writeoptions_destroy(writes); rocksdb_readoptions_destroy(reads);
    rocksdb_destroy_db(options, path, &error); no_error(&error); require(access(path, F_OK) != 0, "DestroyDB kept directory");
    rocksdb_destroy_db(options, root, &error); error_is(&error, "InvalidArgument"); /* Refuses unrelated parent tree. */
    rocksdb_options_destroy(options); require(nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS) == 0, "cleanup");
    puts("PASS RocksDB C subset: ownership, CRUD/empty/binary, CFs, MultiGet, snapshots, iteration, real batch encoding, checkpoints, explicit gaps"); return 0;
}
