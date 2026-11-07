#define _XOPEN_SOURCE 700
#include "axiom/c.h"

#include <assert.h>
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void require(int condition, const char* message) {
    if (!condition) { fprintf(stderr, "FAIL: %s\n", message); exit(1); }
}
static void ok(axiom_status_t status) {
    if (status.code != AXIOM_OK) {
        fprintf(stderr, "FAIL status %u: %s\n", status.code, status.message);
        exit(1);
    }
}
static void code(axiom_status_t status, uint32_t expected) {
    if (status.code != expected) {
        fprintf(stderr, "FAIL expected %u, got %u: %s\n", expected, status.code, status.message);
        exit(1);
    }
}
static axiom_slice_t bytes(const void* data, size_t size) {
    axiom_slice_t result = {data, size};
    return result;
}
static axiom_slice_t str(const char* text) { return bytes(text, strlen(text)); }
static int equal(axiom_slice_t a, axiom_slice_t b) {
    return a.size == b.size && (a.size == 0 || memcmp(a.data, b.data, a.size) == 0);
}
static void expect_value(axiom_db_t* db, const axiom_readoptions_t* reads,
                         const axiom_column_family_t* family, axiom_slice_t key, axiom_slice_t expected) {
    axiom_buffer_t value = {NULL, 0};
    ok(axiom_get(db, reads, family, key, &value));
    require(equal(bytes(value.data, value.size), expected), "Get bytes differ");
    axiom_buffer_free(&value);
    require(value.data == NULL && value.size == 0, "buffer free did not clear output");
    axiom_buffer_free(&value);
}
static void missing(axiom_db_t* db, const axiom_column_family_t* family, axiom_slice_t key) {
    axiom_buffer_t value = {NULL, 0};
    code(axiom_get(db, NULL, family, key, &value), AXIOM_NOT_FOUND);
    require(value.data == NULL && value.size == 0, "missing Get returned bytes");
}
static void iter_key(axiom_iterator_t* iterator, const char* expected) {
    axiom_slice_t key = {NULL, 0}, value = {NULL, 0};
    require(axiom_iterator_valid(iterator), "iterator not valid");
    ok(axiom_iterator_key(iterator, &key));
    ok(axiom_iterator_value(iterator, &value));
    require(equal(key, str(expected)), "iterator key mismatch");
    require(equal(key, value), "iterator value mismatch");
}
static int remove_entry(const char* path, const struct stat* info, int type, struct FTW* state) {
    (void)info; (void)type; (void)state;
    return remove(path);
}
/* A bounded Directory correctness fixture. These are intentionally separate
 * from production/benchmark configuration. WAL is always enabled here. */
static axiom_options_t* fixture_options(void) {
    axiom_options_t* options = NULL;
    ok(axiom_options_create(&options));
    code(axiom_options_set_abort_on_invariant_violation(NULL, 1), AXIOM_INVALID_ARGUMENT);
    ok(axiom_options_set_abort_on_invariant_violation(options, 1));
    ok(axiom_options_set_abort_on_invariant_violation(options, 0));
    ok(axiom_options_set_disable_wal(options, 0));
    ok(axiom_options_set_memory_budget_bytes(options, 8u << 20));
    ok(axiom_options_set_memtable_shards(options, 2));
    ok(axiom_options_set_adaptive_memtable_shards(options, 0));
    ok(axiom_options_set_memtable_bytes(options, 256u << 10));
    ok(axiom_options_set_flush_threads(options, 2));
    ok(axiom_options_set_compaction_threads(options, 2));
    ok(axiom_options_set_k_l0(options, 2));
    ok(axiom_options_set_k_general(options, 2));
    ok(axiom_options_set_routing_bits(options, 12));
    return options;
}

struct writer_arguments {
    axiom_db_t* db;
    axiom_column_family_t* a;
    axiom_column_family_t* b;
};
static void* writer(void* opaque) {
    struct writer_arguments* arguments = opaque;
    axiom_writebatch_t* batch = NULL;
    unsigned i;
    ok(axiom_writebatch_create(arguments->db, &batch));
    for (i = 0; i < 64; ++i) {
        ok(axiom_writebatch_clear(batch));
        ok(axiom_writebatch_put(batch, arguments->a, str("atomic"), bytes(&i, sizeof(i))));
        ok(axiom_writebatch_put(batch, arguments->b, str("atomic"), bytes(&i, sizeof(i))));
        ok(axiom_write(arguments->db, NULL, batch));
    }
    axiom_writebatch_destroy(batch);
    return NULL;
}
static void atomic_visibility(axiom_db_t* db, axiom_column_family_t* a, axiom_column_family_t* b) {
    struct writer_arguments arguments = {db, a, b};
    pthread_t thread;
    unsigned i;
    const axiom_column_family_t* families[] = {a, b};
    axiom_slice_t keys[] = {{"atomic", 6}, {"atomic", 6}};
    require(pthread_create(&thread, NULL, writer, &arguments) == 0, "pthread_create failed");
    for (i = 0; i < 64; ++i) {
        axiom_result_t results[2] = {0};
        ok(axiom_multiget(db, NULL, families, keys, 2, results));
        require(results[0].status.code == AXIOM_OK || results[0].status.code == AXIOM_NOT_FOUND,
                "atomic MultiGet failed");
        require(results[0].status.code == results[1].status.code &&
                equal(bytes(results[0].value.data, results[0].value.size),
                      bytes(results[1].value.data, results[1].value.size)), "partial cross-family batch visibility");
        axiom_results_free(results, 2);
    }
    require(pthread_join(thread, NULL) == 0, "pthread_join failed");
}

int main(void) {
    char root[] = "/tmp/axiom-c-api-XXXXXX";
    char path[sizeof(root) + 32], other_path[sizeof(root) + 32];
    axiom_options_t* options;
    axiom_db_t *db = NULL, *other = NULL, *reopened = NULL;
    axiom_column_family_t *a = NULL, *b = NULL, *foreign = NULL, *recreated = NULL;
    axiom_column_families_t* list = NULL;
    axiom_writeoptions_t* writes = NULL;
    axiom_readoptions_t *reads = NULL, *bounded = NULL;
    axiom_snapshot_t* snapshot = NULL;
    axiom_iterator_t *iterator = NULL, *retained = NULL;
    axiom_writebatch_t* batch = NULL;
    axiom_buffer_t output = {NULL, 0};
    axiom_slice_t key = {NULL, 0};
    uint32_t id = 0, old_id = 0;
    uint64_t number = 0;
    const unsigned char binary_key[] = {'a', 0, 255, 'z'};
    const unsigned char binary_value[] = {0, 255, 'b', 0};
    const axiom_slice_t invalid = {NULL, 1};
    size_t i;

    require(axiom_c_api_version() == AXIOM_C_API_VERSION, "C ABI version differs");
    require(mkdtemp(root) != NULL, "mkdtemp failed");
    require(snprintf(path, sizeof(path), "%s/main", root) > 0, "path formatting failed");
    require(snprintf(other_path, sizeof(other_path), "%s/other", root) > 0, "path formatting failed");
    options = fixture_options();
    code(axiom_open(options, NULL, &db), AXIOM_INVALID_ARGUMENT);
    require(db == NULL, "failed Open retained a handle");
    code(axiom_options_create(NULL), AXIOM_INVALID_ARGUMENT);
    code(axiom_get(NULL, NULL, NULL, str("x"), &output), AXIOM_INVALID_ARGUMENT);
    code(axiom_close(NULL), AXIOM_INVALID_ARGUMENT);
    ok(axiom_open(options, path, &db));
    ok(axiom_open(options, other_path, &other));
    ok(axiom_writeoptions_create(&writes));
    ok(axiom_writeoptions_set_sync(writes, 1));
    ok(axiom_writeoptions_set_no_slowdown(writes, 1));
    ok(axiom_writeoptions_set_lock_timeout_ms(writes, 1000));

    {
        axiom_status_t attempt = axiom_put(db, writes, NULL, bytes(binary_key, sizeof(binary_key)), bytes(binary_value, sizeof(binary_value)));
        require(attempt.code == AXIOM_OK || attempt.code == AXIOM_BUSY, "no_slowdown returned unexpected status");
        if (attempt.code == AXIOM_BUSY) missing(db, NULL, bytes(binary_key, sizeof(binary_key)));
        /* Normal fixture writes may wait for legitimate background pressure.
         * Busy is a successful nonblocking rejection, never an API failure. */
        ok(axiom_writeoptions_set_no_slowdown(writes, 0));
        if (attempt.code == AXIOM_BUSY)
            ok(axiom_put(db, writes, NULL, bytes(binary_key, sizeof(binary_key)), bytes(binary_value, sizeof(binary_value))));
    }
    ok(axiom_put(db, writes, NULL, bytes(NULL, 0), bytes(NULL, 0)));
    expect_value(db, NULL, NULL, bytes(binary_key, sizeof(binary_key)), bytes(binary_value, sizeof(binary_value)));
    expect_value(db, NULL, NULL, bytes(NULL, 0), bytes(NULL, 0));
    code(axiom_put(db, writes, NULL, invalid, str("bad")), AXIOM_INVALID_ARGUMENT);
    code(axiom_put(db, writes, NULL, str("bad"), invalid), AXIOM_INVALID_ARGUMENT);
    code(axiom_delete_range(db, writes, NULL, str("z"), str("a")), AXIOM_INVALID_ARGUMENT);
    missing(db, NULL, str("bad"));

    ok(axiom_column_family_create(db, str("alpha"), 0, &a));
    ok(axiom_column_family_create(db, str("beta"), 0, &b));
    ok(axiom_column_family_create(other, str("alpha"), 0, &foreign));
    ok(axiom_column_family_id(a, &old_id));
    ok(axiom_column_family_name(a, &key));
    require(equal(key, str("alpha")), "family name mismatch");
    ok(axiom_column_family_list(db, &list));
    require(axiom_column_families_count(list) == 3, "family count mismatch");
    for (i = 0; i < 3; ++i) ok(axiom_column_families_at(list, i, &id, &key));
    code(axiom_column_families_at(list, 3, &id, &key), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_drop(db, NULL), AXIOM_INVALID_ARGUMENT);
    code(axiom_put(db, writes, foreign, str("x"), str("bad")), AXIOM_INVALID_ARGUMENT);
    code(axiom_get(db, NULL, foreign, str("x"), &output), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_drop(db, foreign), AXIOM_INVALID_ARGUMENT);

    ok(axiom_put(db, writes, a, str("same"), str("old")));
    ok(axiom_snapshot_create(db, &snapshot));
    ok(axiom_readoptions_create(&reads));
    ok(axiom_readoptions_set_snapshot(reads, snapshot));
    axiom_snapshot_destroy(snapshot); snapshot = NULL;
    ok(axiom_put(db, writes, a, str("same"), str("new")));
    expect_value(db, reads, a, str("same"), str("old"));
    expect_value(db, NULL, a, str("same"), str("new"));
    code(axiom_get(other, reads, NULL, str("same"), &output), AXIOM_INVALID_ARGUMENT);
    code(axiom_iterator_create(other, reads, NULL, &iterator), AXIOM_INVALID_ARGUMENT);
    require(iterator == NULL, "foreign snapshot created an iterator");

    ok(axiom_writebatch_create(db, &batch));
    ok(axiom_writebatch_put(batch, a, str("same"), str("batch-a")));
    ok(axiom_writebatch_put(batch, b, str("same"), str("batch-b")));
    ok(axiom_writebatch_put(batch, NULL, str("same"), str("batch-default")));
    code(axiom_writebatch_put(batch, foreign, str("x"), str("bad")), AXIOM_INVALID_ARGUMENT);
    code(axiom_writebatch_delete_range(batch, a, str("z"), str("a")), AXIOM_INVALID_ARGUMENT);
    require(axiom_writebatch_count(batch) == 3, "failed append changed batch");
    code(axiom_write(other, writes, batch), AXIOM_INVALID_ARGUMENT);
    ok(axiom_write(db, writes, batch));
    {
        const axiom_column_family_t* families[] = {a, b, NULL, a, foreign, a};
        const axiom_slice_t keys[] = {{"same", 4}, {"same", 4}, {"same", 4}, {"absent", 6}, {"same", 4}, {NULL, 1}};
        axiom_result_t results[6] = {0};
        ok(axiom_multiget(db, NULL, families, keys, 6, results));
        for (i = 0; i < 3; ++i) ok(results[i].status);
        require(equal(bytes(results[0].value.data, results[0].value.size), str("batch-a")), "MultiGet alpha mismatch");
        require(equal(bytes(results[1].value.data, results[1].value.size), str("batch-b")), "MultiGet beta mismatch");
        require(equal(bytes(results[2].value.data, results[2].value.size), str("batch-default")), "MultiGet default mismatch");
        code(results[3].status, AXIOM_NOT_FOUND);
        code(results[4].status, AXIOM_INVALID_ARGUMENT);
        code(results[5].status, AXIOM_INVALID_ARGUMENT);
        axiom_results_free(results, 6);
        axiom_results_free(results, 6);
        code(axiom_multiget(other, reads, NULL, keys, 6, results), AXIOM_INVALID_ARGUMENT);
        for (i = 0; i < 6; ++i) { code(results[i].status, AXIOM_INVALID_ARGUMENT); require(!results[i].value.data, "setup failure leaked value"); }
        code(axiom_multiget(db, NULL, NULL, NULL, 6, results), AXIOM_INVALID_ARGUMENT);
        axiom_results_free(results, 6);
    }
    ok(axiom_multiget(db, NULL, NULL, NULL, 0, NULL));
    atomic_visibility(db, a, b);

    ok(axiom_writebatch_clear(batch));
    ok(axiom_writebatch_put(batch, NULL, str("must-not-publish"), str("bad")));
    ok(axiom_writebatch_put(batch, a, str("same"), str("bad")));
    ok(axiom_iterator_create(db, reads, a, &retained));
    ok(axiom_column_family_drop(db, a));
    code(axiom_write(db, writes, batch), AXIOM_INVALID_ARGUMENT);
    missing(db, NULL, str("must-not-publish"));
    code(axiom_put(db, writes, a, str("x"), str("bad")), AXIOM_INVALID_ARGUMENT);
    ok(axiom_iterator_seek(retained, str("same")));
    ok(axiom_iterator_value(retained, &key));
    require(equal(key, str("old")), "drop lost retained iterator snapshot");
    ok(axiom_column_family_create(db, str("alpha"), 0, &recreated));
    ok(axiom_column_family_id(recreated, &id));
    require(id > old_id, "dropped family id reused");
    missing(db, recreated, str("same"));

    /* Bounds and snapshots belong to the read options/iterator, not callers. */
    {
        const char* keys[] = {"a", "b", "c", "d", "prefix-1", "prefix-2", "q"};
        char low[] = "b", high[] = "d";
        axiom_slice_t lower = bytes(low, 1), upper = bytes(high, 1);
        for (i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
            ok(axiom_put(db, writes, recreated, str(keys[i]), str(keys[i])));
        ok(axiom_readoptions_create(&bounded));
        ok(axiom_readoptions_set_lower_bound(bounded, &lower));
        ok(axiom_readoptions_set_upper_bound(bounded, &upper));
        low[0] = 'z'; high[0] = 'a';
        ok(axiom_iterator_create(db, bounded, recreated, &iterator));
        axiom_readoptions_destroy(bounded); bounded = NULL;
        ok(axiom_iterator_seek_to_first(iterator)); iter_key(iterator, "b");
        ok(axiom_iterator_next(iterator)); iter_key(iterator, "c");
        ok(axiom_iterator_next(iterator));
        require(!axiom_iterator_valid(iterator), "forward iterator escaped upper bound");
        ok(axiom_iterator_status(iterator));
        code(axiom_iterator_next(iterator), AXIOM_INVALID_ARGUMENT);
        code(axiom_iterator_key(iterator, &key), AXIOM_INVALID_ARGUMENT);
        ok(axiom_iterator_seek_to_last(iterator)); iter_key(iterator, "c");
        ok(axiom_iterator_prev(iterator)); iter_key(iterator, "b");
        ok(axiom_iterator_prev(iterator));
        require(!axiom_iterator_valid(iterator), "reverse iterator escaped lower bound");
        ok(axiom_iterator_status(iterator));
        ok(axiom_iterator_seek_for_prev(iterator, str("d"))); iter_key(iterator, "c");
        ok(axiom_iterator_seek(iterator, str("a"))); iter_key(iterator, "b");
        axiom_iterator_destroy(iterator); iterator = NULL;
        ok(axiom_readoptions_create(&bounded));
        ok(axiom_readoptions_set_lower_bound(bounded, &lower));
        ok(axiom_readoptions_set_upper_bound(bounded, &upper));
        code(axiom_iterator_create(db, bounded, recreated, &iterator), AXIOM_INVALID_ARGUMENT);
        require(!iterator, "reversed bounds created iterator");
        ok(axiom_readoptions_set_lower_bound(bounded, NULL));
        ok(axiom_readoptions_set_upper_bound(bounded, NULL));
        ok(axiom_readoptions_set_prefix_same_as_start(bounded, 1));
        ok(axiom_iterator_create(db, bounded, recreated, &iterator));
        ok(axiom_iterator_seek(iterator, str("prefix-"))); iter_key(iterator, "prefix-1");
        ok(axiom_iterator_next(iterator)); iter_key(iterator, "prefix-2");
        ok(axiom_iterator_next(iterator));
        require(!axiom_iterator_valid(iterator), "iterator escaped seek prefix");
        ok(axiom_iterator_status(iterator));
        axiom_iterator_destroy(iterator); iterator = NULL;
        axiom_readoptions_destroy(bounded); bounded = NULL;
    }
    ok(axiom_delete_range(db, writes, recreated, str("b"), str("d")));
    missing(db, recreated, str("b")); missing(db, recreated, str("c"));
    expect_value(db, NULL, recreated, str("d"), str("d"));
    ok(axiom_delete(db, writes, recreated, str("a")));
    missing(db, recreated, str("a"));
    ok(axiom_writebatch_clear(batch));
    ok(axiom_writebatch_delete(batch, recreated, str("d")));
    ok(axiom_writebatch_delete_range(batch, recreated, str("prefix-"), str("q")));
    ok(axiom_write(db, writes, batch));
    missing(db, recreated, str("d")); missing(db, recreated, str("prefix-1"));
    expect_value(db, NULL, recreated, str("q"), str("q"));

    ok(axiom_get_int_property(db, str("axiom.num-transactions"), &number));
    require(number == 0, "unexpected transactions");
    code(axiom_get_int_property(db, str("axiom.not-a-property"), &number), AXIOM_NOT_FOUND);
    ok(axiom_get_property(db, str("axiom.runs-per-tier"), &output));
    require(output.size >= 2 && ((char*)output.data)[0] == '[', "property was not JSON array bytes");
    axiom_buffer_free(&output);
    code(axiom_get_property(db, str("axiom.not-a-property"), &output), AXIOM_NOT_FOUND);
    ok(axiom_flush(db));
    ok(axiom_snapshot_create(db, &snapshot));
    ok(axiom_close(db)); ok(axiom_close(db));
    code(axiom_get(db, NULL, NULL, str("same"), &output), AXIOM_SHUTDOWN_IN_PROGRESS);
    {
        axiom_snapshot_t* failed = NULL;
        code(axiom_snapshot_create(db, &failed), AXIOM_SHUTDOWN_IN_PROGRESS);
        require(failed == NULL, "closed snapshot create retained a handle");
    }
    axiom_destroy(db); db = NULL;
    code(axiom_iterator_seek_to_first(retained), AXIOM_SHUTDOWN_IN_PROGRESS);
    code(axiom_iterator_status(retained), AXIOM_SHUTDOWN_IN_PROGRESS);
    require(!axiom_iterator_valid(retained), "iterator remained usable after destroy");
    code(axiom_writebatch_put(batch, NULL, str("x"), str("bad")), AXIOM_SHUTDOWN_IN_PROGRESS);
    ok(axiom_column_family_name(a, &key));
    require(equal(key, str("alpha")), "closed family metadata lifetime lost");
    require(axiom_column_families_count(list) == 3, "closed database destroyed family list");
    ok(axiom_options_load(options, path));
    ok(axiom_options_set_create_if_missing(options, 0));
    ok(axiom_open(options, path, &reopened));
    code(axiom_get(reopened, NULL, b, str("same"), &output), AXIOM_INVALID_ARGUMENT);
    code(axiom_get(reopened, reads, NULL, str("same"), &output), AXIOM_INVALID_ARGUMENT);
    code(axiom_write(reopened, writes, batch), AXIOM_INVALID_ARGUMENT);
    expect_value(reopened, NULL, NULL, bytes(binary_key, sizeof(binary_key)), bytes(binary_value, sizeof(binary_value)));
    axiom_column_family_destroy(b); b = NULL;
    ok(axiom_column_family_get(reopened, str("beta"), &b));
    expect_value(reopened, NULL, b, str("same"), str("batch-b"));

    axiom_snapshot_destroy(snapshot);
    axiom_iterator_destroy(retained);
    axiom_readoptions_destroy(reads);
    axiom_writebatch_destroy(batch);
    axiom_column_family_destroy(a);
    axiom_column_family_destroy(b);
    axiom_column_family_destroy(recreated);
    axiom_column_family_destroy(foreign);
    axiom_column_families_destroy(list);
    axiom_writeoptions_destroy(writes);
    axiom_options_destroy(options);
    ok(axiom_close(reopened)); axiom_destroy(reopened);
    ok(axiom_close(other)); axiom_destroy(other);
    axiom_destroy(NULL); axiom_snapshot_destroy(NULL); axiom_iterator_destroy(NULL);
    axiom_buffer_free(NULL); axiom_results_free(NULL, 0);
    require(nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS) == 0, "fixture cleanup failed");
    puts("PASS pure C API: WAL sync, binary bytes, batches, snapshots, iteration, ownership, close and reopen");
    return 0;
}
