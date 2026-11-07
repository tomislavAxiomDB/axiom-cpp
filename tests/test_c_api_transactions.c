#define _XOPEN_SOURCE 700
#include "axiom/c.h"
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void require(int condition, const char* why) { if (!condition) { fprintf(stderr, "FAIL %s\n", why); exit(1); } }
static void ok(axiom_status_t s) { if (s.code) { fprintf(stderr, "FAIL %u: %s\n", s.code, s.message); exit(1); } }
static void code(axiom_status_t s, uint32_t wanted) { if (s.code != wanted) { fprintf(stderr, "FAIL expected %u got %u: %s\n", wanted, s.code, s.message); exit(1); } }
static axiom_slice_t str(const char* s) { axiom_slice_t result = {s, strlen(s)}; return result; }
static void value(axiom_buffer_t* got, const char* expected) {
    require(got->size == strlen(expected) && (!got->size || !memcmp(got->data, expected, got->size)), "wrong value");
    axiom_buffer_free(got);
}
static void get(axiom_db_t* db, const axiom_column_family_t* cf, const char* key, const char* expected) {
    axiom_buffer_t out = {0}; ok(axiom_get(db, NULL, cf, str(key), &out)); value(&out, expected);
}
static void tget(axiom_transaction_t* tx, const axiom_column_family_t* cf, const char* key, const char* expected) {
    axiom_buffer_t out = {0}; ok(axiom_transaction_get(tx, cf, str(key), &out)); value(&out, expected);
}
static axiom_transaction_t* begin(axiom_db_t* db, const axiom_writeoptions_t* writes, const axiom_transactionoptions_t* options) {
    axiom_transaction_t* tx = NULL; ok(axiom_transaction_begin(db, writes, options, &tx)); return tx;
}
static void rollback(axiom_transaction_t* tx) { ok(axiom_transaction_rollback(tx)); axiom_transaction_destroy(tx); }
static int remove_entry(const char* path, const struct stat* st, int type, struct FTW* state) {
    (void)st; (void)type; (void)state; return remove(path);
}
/* Small WAL-on directory correctness geometry, independent of benchmark profiles. */
static axiom_options_t* fixture(void) {
    axiom_options_t* o = NULL; ok(axiom_options_create(&o));
    ok(axiom_options_set_memory_budget_bytes(o, 8u << 20));
    ok(axiom_options_set_memtable_shards(o, 2)); ok(axiom_options_set_adaptive_memtable_shards(o, 0));
    ok(axiom_options_set_memtable_bytes(o, 256u << 10)); ok(axiom_options_set_flush_threads(o, 2));
    ok(axiom_options_set_compaction_threads(o, 2)); ok(axiom_options_set_k_l0(o, 2));
    ok(axiom_options_set_k_general(o, 2)); ok(axiom_options_set_routing_bits(o, 12)); return o;
}
int main(void) {
    char root[] = "/tmp/axiom-c-transactions-XXXXXX", path[128], other_path[128];
    axiom_options_t* options = fixture();
    axiom_db_t *db = NULL, *other = NULL;
    axiom_column_family_t *cf = NULL, *foreign = NULL;
    axiom_transactionoptions_t* tx_options = NULL;
    axiom_writeoptions_t* sync = NULL;
    axiom_transaction_t *a, *b;
    axiom_iterator_t* retained = NULL;
    axiom_buffer_t out = {0};
    axiom_slice_t bytes = {0};
    uint64_t sequence = 0;
    require(mkdtemp(root) != NULL, "mkdtemp");
    snprintf(path, sizeof(path), "%s/db", root); snprintf(other_path, sizeof(other_path), "%s/other", root);
    ok(axiom_open(options, path, &db)); ok(axiom_open(options, other_path, &other));
    ok(axiom_column_family_create(db, str("other"), 0, &cf));
    ok(axiom_column_family_get(other, str("default"), &foreign));
    ok(axiom_writeoptions_create(&sync)); ok(axiom_writeoptions_set_sync(sync, 1));
    ok(axiom_transactionoptions_create(&tx_options));
    code(axiom_transactionoptions_set_mode(tx_options, 55), AXIOM_INVALID_ARGUMENT);
    code(axiom_transactionoptions_set_lock_timeout_ms(tx_options, -1), AXIOM_INVALID_ARGUMENT);
    ok(axiom_put(db, sync, NULL, str("key"), str("old")));
    a = begin(db, sync, NULL); b = begin(db, sync, NULL);
    ok(axiom_transaction_put(a, NULL, str("key"), str("a")));
    ok(axiom_transaction_put(a, cf, str("key"), str("family")));
    ok(axiom_transaction_put(b, NULL, str("key"), str("b")));
    get(db, NULL, "key", "old"); tget(a, NULL, "key", "a");
    code(axiom_transaction_put(a, foreign, str("x"), str("bad")), AXIOM_INVALID_ARGUMENT);
    {
        const axiom_column_family_t* families[] = {NULL, cf, foreign, NULL};
        axiom_slice_t keys[] = {{"key", 3}, {"key", 3}, {"key", 3}, {NULL, 1}};
        axiom_result_t results[4] = {0};
        ok(axiom_transaction_multiget(a, families, keys, 4, results));
        ok(results[0].status); value(&results[0].value, "a");
        ok(results[1].status); value(&results[1].value, "family");
        code(results[2].status, AXIOM_INVALID_ARGUMENT); code(results[3].status, AXIOM_INVALID_ARGUMENT);
        axiom_results_free(results, 4);
        code(axiom_transaction_multiget(NULL, NULL, keys, 4, results), AXIOM_INVALID_ARGUMENT);
        for (size_t i = 0; i < 4; ++i) code(results[i].status, AXIOM_INVALID_ARGUMENT);
    }
    ok(axiom_transaction_set_savepoint(a)); ok(axiom_transaction_delete(a, NULL, str("key")));
    code(axiom_transaction_get(a, NULL, str("key"), &out), AXIOM_NOT_FOUND);
    ok(axiom_transaction_rollback_to_savepoint(a)); tget(a, NULL, "key", "a");
    code(axiom_transaction_rollback_to_savepoint(a), AXIOM_NOT_FOUND);
    ok(axiom_transaction_iterator_create(a, NULL, NULL, &retained));
    ok(axiom_transaction_put(a, NULL, str("key"), str("after-iterator")));
    ok(axiom_transaction_commit(a));
    code(axiom_transaction_put(a, NULL, str("late"), str("bad")), AXIOM_ABORTED);
    axiom_transaction_destroy(a);
    code(axiom_transaction_commit(b), AXIOM_BUSY); rollback(b);
    ok(axiom_iterator_seek(retained, str("key"))); ok(axiom_iterator_value(retained, &bytes));
    require(bytes.size == 1 && !memcmp(bytes.data, "a", 1), "transaction iterator did not own its old view");
    get(db, NULL, "key", "after-iterator"); get(db, cf, "key", "family");
    ok(axiom_get_with_sequence(db, NULL, NULL, str("key"), &out, &sequence));
    require(sequence != UINT64_MAX && sequence > 0, "GetWithSeq lost native sequence"); value(&out, "after-iterator");
    code(axiom_get_with_sequence(db, NULL, NULL, str("missing"), &out, &sequence), AXIOM_NOT_FOUND);
    require(sequence == UINT64_MAX && !out.data, "failed GetWithSeq retained outputs");
    a = begin(db, sync, NULL);
    code(axiom_transaction_insert(a, NULL, str("key"), str("bad")), AXIOM_INVALID_ARGUMENT);
    ok(axiom_transaction_insert(a, NULL, str("new"), str("inserted")));
    ok(axiom_transaction_commit(a)); axiom_transaction_destroy(a); get(db, NULL, "new", "inserted");
    /* Snapshot read conflict is required only under serializable mode. */
    ok(axiom_transactionoptions_set_serializable(tx_options, 1)); a = begin(db, sync, tx_options);
    tget(a, NULL, "key", "after-iterator"); ok(axiom_put(db, sync, NULL, str("key"), str("changed")));
    ok(axiom_transaction_put(a, NULL, str("different"), str("bad")));
    code(axiom_transaction_commit(a), AXIOM_BUSY); rollback(a);
    a = begin(db, sync, NULL);
    code(axiom_transaction_get_for_update(a, NULL, str("missing"), &out), AXIOM_NOT_FOUND);
    ok(axiom_put(db, sync, NULL, str("missing"), str("appeared")));
    code(axiom_transaction_commit(a), AXIOM_BUSY); rollback(a);
    /* Range predicates and derived writes use the native ownership contract. */
    a = begin(db, sync, NULL);
    ok(axiom_transaction_require_empty_range(a, NULL, str("range/"), str("range0")));
    ok(axiom_put(db, sync, NULL, str("range/a"), str("appeared")));
    code(axiom_transaction_commit(a), AXIOM_BUSY); rollback(a);
    a = begin(db, sync, NULL);
    ok(axiom_transaction_require_empty_range_unless_put(a, NULL, str("range/"), str("range0"), str("parent")));
    ok(axiom_transaction_put(a, NULL, str("parent"), str("restored")));
    { axiom_slice_t keys[] = {{"index/a", 7}}, values[] = {{"derived", 7}};
      ok(axiom_transaction_track_for_update(a, NULL, keys, 1));
      ok(axiom_transaction_put_untracked(a, NULL, keys, values, 1)); }
    ok(axiom_transaction_commit(a)); axiom_transaction_destroy(a); get(db, NULL, "index/a", "derived");
    /* Pessimistic lock held across calls rejects an independent no-wait write. */
    ok(axiom_transactionoptions_set_serializable(tx_options, 0));
    ok(axiom_transactionoptions_set_mode(tx_options, AXIOM_TRANSACTION_PESSIMISTIC));
    ok(axiom_transactionoptions_set_lock_timeout_ms(tx_options, 0));
    a = begin(db, sync, tx_options);
    { axiom_slice_t keys[] = {{"key", 3}, {"absent", 6}}; axiom_result_t results[2] = {0};
      ok(axiom_transaction_multiget_for_update(a, NULL, keys, 2, results));
      ok(results[0].status); code(results[1].status, AXIOM_NOT_FOUND); axiom_results_free(results, 2); }
    ok(axiom_writeoptions_set_no_slowdown(sync, 1));
    code(axiom_put(db, sync, NULL, str("key"), str("blocked")), AXIOM_BUSY);
    ok(axiom_writeoptions_set_no_slowdown(sync, 0)); rollback(a);
    ok(axiom_put(db, sync, NULL, str("key"), str("unblocked")));
    a = begin(db, sync, NULL);
    { axiom_readoptions_t* reads = NULL; axiom_snapshot_t* snap = NULL; axiom_iterator_t* invalid = NULL;
      ok(axiom_readoptions_create(&reads)); ok(axiom_snapshot_create(db, &snap));
      ok(axiom_readoptions_set_snapshot(reads, snap));
      code(axiom_transaction_iterator_create(a, reads, NULL, &invalid), AXIOM_INVALID_ARGUMENT);
      require(invalid == NULL, "failed transaction iterator retained handle");
      axiom_snapshot_destroy(snap); axiom_readoptions_destroy(reads); }
    ok(axiom_transaction_put(a, NULL, str("uncommitted"), str("must-not-persist")));
    ok(axiom_close(db)); axiom_destroy(db); db = NULL;
    code(axiom_transaction_commit(a), AXIOM_SHUTDOWN_IN_PROGRESS);
    code(axiom_transaction_get(a, NULL, str("key"), &out), AXIOM_SHUTDOWN_IN_PROGRESS);
    rollback(a); code(axiom_iterator_seek_to_first(retained), AXIOM_SHUTDOWN_IN_PROGRESS);
    axiom_iterator_destroy(retained); axiom_column_family_destroy(cf);
    ok(axiom_options_set_create_if_missing(options, 0)); ok(axiom_open(options, path, &db));
    get(db, NULL, "key", "unblocked"); get(db, NULL, "new", "inserted");
    code(axiom_get(db, NULL, NULL, str("uncommitted"), &out), AXIOM_NOT_FOUND);
    ok(axiom_close(db)); axiom_destroy(db); ok(axiom_close(other)); axiom_destroy(other);
    axiom_column_family_destroy(foreign); axiom_transactionoptions_destroy(tx_options);
    axiom_writeoptions_destroy(sync); axiom_options_destroy(options);
    axiom_transaction_destroy(NULL); axiom_transactionoptions_destroy(NULL);
    require(nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS) == 0, "cleanup");
    puts("PASS C transactions: conflicts, snapshots, locks, predicates, ownership, sync reopen"); return 0;
}
