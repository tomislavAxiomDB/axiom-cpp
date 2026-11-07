#define _XOPEN_SOURCE 700
#include "axiom/c.h"
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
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
struct callback_state { atomic_uint destroyed, calls; atomic_int mode; atomic_ullong micros; };
static void destroyed(void* context) { struct callback_state* state = context; atomic_fetch_add(&state->destroyed, 1); }
static uint64_t now(void* context) { struct callback_state* state = context; return atomic_load(&state->micros); }
static axiom_status_t concat(void* context, axiom_slice_t left, axiom_slice_t right, axiom_emit_fn emit, void* output) {
    struct callback_state* state = context; axiom_status_t status = {0}; char bytes[128];
    atomic_fetch_add(&state->calls, 1);
    switch (atomic_load(&state->mode)) {
        case 1: return status; /* Missing output must fail. */
        case 2: emit(output, str("one")); emit(output, str("two")); return status; /* Ignored emitter error stays sticky. */
        case 3: { axiom_slice_t invalid = {NULL, 1}; emit(output, invalid); return status; }
        case 4: status.code = UINT32_MAX; return status;
        case 5: status.code = AXIOM_TIMED_OUT; memset(status.message, 'x', sizeof(status.message)); return status;
    }
    require(left.size + right.size < sizeof(bytes), "callback test buffer overflow");
    if (left.size) memcpy(bytes, left.data, left.size); if (right.size) memcpy(bytes + left.size, right.data, right.size);
    { axiom_slice_t result = {bytes, left.size + right.size}; status = emit(output, result); }
    memset(bytes, '!', sizeof(bytes)); return status; /* The API must own the emitted bytes. */
}
static axiom_status_t partial(void* context, axiom_slice_t key, axiom_slice_t older, axiom_slice_t newer, axiom_emit_fn emit, void* output) {
    (void)key; return concat(context, older, newer, emit, output);
}
static axiom_status_t full(void* context, axiom_slice_t key, const axiom_slice_t* existing, axiom_slice_t operand, axiom_emit_fn emit, void* output) {
    axiom_slice_t empty = {NULL, 0}; (void)key; return concat(context, existing ? *existing : empty, operand, emit, output);
}
static axiom_status_t filter(void* context, uint64_t sequence, int bottommost, axiom_slice_t key, axiom_slice_t value,
                              uint32_t* decision, axiom_emit_fn emit, void* output) {
    struct callback_state* state = context; axiom_status_t status = {0}; (void)sequence; (void)bottommost; (void)value;
    atomic_fetch_add(&state->calls, 1);
    if (atomic_load(&state->mode)) { *decision = 999; return status; }
    if (key.size == 6 && !memcmp(key.data, "remove", 6)) *decision = AXIOM_FILTER_REMOVE;
    else if (key.size == 6 && !memcmp(key.data, "change", 6)) { *decision = AXIOM_FILTER_CHANGE_VALUE; return emit(output, str("changed")); }
    else *decision = AXIOM_FILTER_KEEP;
    return status;
}
static axiom_status_t log_write(void* context, uint32_t level, axiom_slice_t component, axiom_slice_t message) {
    struct callback_state* state = context; axiom_status_t status = {0};
    require(level <= AXIOM_LOG_TRACE && (component.data || !component.size) && (message.data || !message.size), "invalid logger callback inputs");
    atomic_fetch_add(&state->calls, 1);
    if (atomic_load(&state->mode)) status.code = AXIOM_IO_ERROR;
    return status;
}
static axiom_status_t log_flush(void* context) {
    struct callback_state* state = context; axiom_status_t status = {0};
    if (atomic_load(&state->mode)) status.code = AXIOM_IO_ERROR;
    return status;
}
static void file_logger(const char* root) {
    char path[160], buffer[32] = {0}; axiom_logger_t *logger = NULL, *competing = NULL; uint64_t failures = 0;
    code(axiom_logger_create_rotating_file("relative.log", 12, 2, AXIOM_LOG_INFO, &logger), AXIOM_INVALID_ARGUMENT);
    require(!logger, "failed file logger returned handle");
    snprintf(path, sizeof(path), "%s/explicit.log", root);
    ok(axiom_logger_create_rotating_file(path, 12, 2, AXIOM_LOG_INFO, &logger));
    code(axiom_logger_create_rotating_file(path, 12, 2, AXIOM_LOG_INFO, &competing), AXIOM_BUSY);
    require(!competing, "competing logger returned handle");
    ok(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("one")));
    ok(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("two")));
    ok(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("three")));
    code(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("longer-than-capacity")), AXIOM_INVALID_ARGUMENT);
    ok(axiom_logger_failure_count(logger, &failures)); require(failures == 1, "file logger failures"); ok(axiom_logger_flush(logger));
    { FILE* file = fopen(path, "rb"); require(file != NULL, "open explicit log");
      require(fread(buffer, 1, sizeof(buffer), file) == 6 && !memcmp(buffer, "three\n", 6), "file logger rotation or bytes"); fclose(file); }
    axiom_logger_destroy(logger); logger = NULL;
    ok(axiom_logger_create_stderr(AXIOM_LOG_ERROR, &logger));
    require(!axiom_logger_enabled(logger, AXIOM_LOG_INFO), "stderr level ignored");
    ok(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("suppressed"))); axiom_logger_destroy(logger);
}
int main(void) {
    char root[] = "/tmp/axiom-c-callbacks-XXXXXX", path[128];
    struct callback_state merge_state = {0}, filter_state = {0}, clock_state = {0}, logger_state = {0};
    axiom_logger_t* logger = NULL;
    axiom_options_t* options = fixture(); axiom_db_t* db = NULL;
    axiom_merge_operator_t *merge = NULL, *invalid = NULL;
    axiom_compaction_filter_t* filtering = NULL; axiom_clock_t* clock = NULL;
    axiom_column_family_options_t* cf_options = NULL; axiom_column_family_t *cf = NULL, *ttl = NULL;
    axiom_buffer_t out = {0}; axiom_writebatch_t* batch = NULL; axiom_transaction_t* transaction = NULL;
    require(mkdtemp(root) != NULL, "mkdtemp"); snprintf(path, sizeof(path), "%s/db", root);
    file_logger(root);
    code(axiom_logger_create(99, &logger_state, destroyed, log_write, log_flush, &logger), AXIOM_INVALID_ARGUMENT);
    require(!logger && !atomic_load(&logger_state.destroyed), "failed logger create transferred ownership");
    ok(axiom_logger_create(AXIOM_LOG_INFO, &logger_state, destroyed, log_write, log_flush, &logger));
    { uint32_t level = 99; uint64_t failures = 0;
      ok(axiom_logger_maximum_level(logger, &level)); require(level == AXIOM_LOG_INFO && !strcmp(axiom_log_level_name(level), "INFO"), "logger level metadata");
      require(axiom_logger_enabled(logger, AXIOM_LOG_ERROR) && !axiom_logger_enabled(logger, AXIOM_LOG_DEBUG), "logger enabled threshold");
      ok(axiom_logger_log(logger, AXIOM_LOG_INFO, str("test"), str("record")));
      ok(axiom_logger_log(logger, AXIOM_LOG_DEBUG, str("test"), str("suppressed")));
      require(atomic_load(&logger_state.calls) == 1, "disabled logger callback ran");
      code(axiom_logger_set_maximum_level(NULL, AXIOM_LOG_DEBUG), AXIOM_INVALID_ARGUMENT);
      code(axiom_logger_set_maximum_level(logger, 99), AXIOM_INVALID_ARGUMENT);
      ok(axiom_logger_maximum_level(logger, &level)); require(level == AXIOM_LOG_INFO, "invalid update changed logger level");
      ok(axiom_logger_set_maximum_level(logger, AXIOM_LOG_DEBUG));
      require(axiom_logger_enabled(logger, AXIOM_LOG_DEBUG), "updated logger threshold ignored");
      ok(axiom_logger_log(logger, AXIOM_LOG_DEBUG, str("test"), str("enabled")));
      require(atomic_load(&logger_state.calls) == 2, "enabled callback did not run after update");
      ok(axiom_logger_set_maximum_level(logger, AXIOM_LOG_INFO));
      atomic_store(&logger_state.mode, 1); code(axiom_logger_log(logger, AXIOM_LOG_ERROR, str("test"), str("failed")), AXIOM_IO_ERROR);
      ok(axiom_logger_failure_count(logger, &failures)); require(failures == 1, "custom logger failures");
      atomic_store(&logger_state.mode, 0); ok(axiom_logger_flush(logger)); }
    ok(axiom_options_set_logger(options, logger)); axiom_logger_destroy(logger); logger = NULL;
    atomic_store(&logger_state.mode, 1); /* Diagnostic failures never reject DB creation/writes. */
    code(axiom_merge_operator_create("bad", &merge_state, destroyed, NULL, full, &invalid), AXIOM_INVALID_ARGUMENT);
    require(!invalid && atomic_load(&merge_state.destroyed) == 0, "failed create transferred callback ownership");
    ok(axiom_merge_operator_create("C.concat.v1", &merge_state, destroyed, partial, full, &merge));
    ok(axiom_compaction_filter_create("C.filter.v1", &filter_state, destroyed, filter, &filtering));
    atomic_store(&clock_state.micros, 100000000);
    ok(axiom_clock_create(&clock_state, destroyed, now, &clock));
    ok(axiom_options_set_merge_operator(options, str("default"), merge));
    ok(axiom_options_set_compaction_filter(options, str("default"), filtering)); ok(axiom_options_set_clock(options, clock));
    ok(axiom_column_family_options_create(&cf_options));
    ok(axiom_column_family_options_set_merge_operator(cf_options, merge));
    ok(axiom_column_family_options_set_compaction_filter(cf_options, filtering));
    ok(axiom_open(options, path, &db));
    { uint64_t failures = 0; ok(axiom_get_int_property(db, str("axiom.logger-errors"), &failures));
      require(failures > 0 && !atomic_load(&logger_state.destroyed), "DB logger did not retain/count failing sink"); }
    ok(axiom_column_family_create_with_options(db, str("callbacks"), cf_options, &cf));
    ok(axiom_column_family_options_set_merge_operator(cf_options, NULL));
    ok(axiom_column_family_options_set_compaction_filter(cf_options, NULL));
    ok(axiom_column_family_options_set_ttl_seconds(cf_options, 3));
    ok(axiom_column_family_create_with_options(db, str("ttl"), cf_options, &ttl));
    axiom_column_family_options_destroy(cf_options);
    /* Persisted family callback bindings require explicit registrations on reopen. */
    ok(axiom_options_set_merge_operator(options, str("callbacks"), merge));
    ok(axiom_options_set_compaction_filter(options, str("callbacks"), filtering));
    axiom_merge_operator_destroy(merge); axiom_compaction_filter_destroy(filtering); axiom_clock_destroy(clock);
    require(!atomic_load(&merge_state.destroyed) && !atomic_load(&filter_state.destroyed) && !atomic_load(&clock_state.destroyed), "callback handle destroyed a live binding");
    ok(axiom_put(db, NULL, NULL, str("merged"), str("base")));
    ok(axiom_merge(db, NULL, NULL, str("merged"), str("+one")));
    ok(axiom_writebatch_create(db, &batch)); ok(axiom_writebatch_merge(batch, NULL, str("merged"), str("+two")));
    ok(axiom_writebatch_merge(batch, cf, str("merged"), str("family"))); ok(axiom_write(db, NULL, batch)); axiom_writebatch_destroy(batch);
    get(db, NULL, "merged", "base+one+two"); get(db, cf, "merged", "family");
    ok(axiom_transaction_begin(db, NULL, NULL, &transaction)); ok(axiom_transaction_merge(transaction, NULL, str("merged"), str("+tx")));
    ok(axiom_transaction_get(transaction, NULL, str("merged"), &out)); value(&out, "base+one+two+tx");
    ok(axiom_transaction_commit(transaction)); axiom_transaction_destroy(transaction); get(db, NULL, "merged", "base+one+two+tx");
    for (int mode = 1; mode <= 5; ++mode) {
        atomic_store(&merge_state.mode, mode);
        code(axiom_get(db, NULL, NULL, str("merged"), &out), mode == 5 ? AXIOM_TIMED_OUT : AXIOM_INVALID_ARGUMENT);
        require(out.data == NULL, "failed callback returned bytes");
    }
    atomic_store(&merge_state.mode, 0); get(db, NULL, "merged", "base+one+two+tx");
    ok(axiom_put(db, NULL, NULL, str("change"), str("before"))); ok(axiom_put(db, NULL, NULL, str("remove"), str("before")));
    ok(axiom_compact_range(db, NULL, NULL, NULL)); get(db, NULL, "change", "changed");
    code(axiom_get(db, NULL, NULL, str("remove"), &out), AXIOM_NOT_FOUND);
    require(atomic_load(&filter_state.calls) > 0 && atomic_load(&merge_state.calls) > 0, "callbacks not invoked");
    atomic_store(&filter_state.mode, 1); ok(axiom_put(db, NULL, NULL, str("change"), str("preserve-on-error")));
    ok(axiom_compact_range(db, NULL, NULL, NULL)); get(db, NULL, "change", "preserve-on-error");
    { uint64_t refusals = 0; ok(axiom_get_int_property(db, str("axiom.compaction-filter-refusals"), &refusals)); require(refusals > 0, "invalid filter decision was not reported"); }
    atomic_store(&filter_state.mode, 0);
    { axiom_snapshot_t* snapshot = NULL; uint64_t micros = 0;
      ok(axiom_snapshot_create(db, &snapshot)); ok(axiom_snapshot_read_time_micros(snapshot, &micros));
      require(micros == 100000000, "snapshot lost TTL clock time"); axiom_snapshot_destroy(snapshot); }
    ok(axiom_put(db, NULL, ttl, str("expires"), str("live"))); get(db, ttl, "expires", "live");
    atomic_store(&clock_state.micros, 103000000); code(axiom_get(db, NULL, ttl, str("expires"), &out), AXIOM_NOT_FOUND);
    ok(axiom_close(db)); axiom_destroy(db); axiom_column_family_destroy(cf); axiom_column_family_destroy(ttl); db = NULL;
    { axiom_options_t* missing = fixture(); code(axiom_open(missing, path, &db), AXIOM_INVALID_ARGUMENT); require(!db, "missing callbacks opened database"); axiom_options_destroy(missing); }
    ok(axiom_options_load(options, path));
    ok(axiom_open(options, path, &db)); get(db, NULL, "merged", "base+one+two+tx");
    axiom_options_destroy(options); require(!atomic_load(&merge_state.destroyed) && !atomic_load(&filter_state.destroyed) && !atomic_load(&clock_state.destroyed), "DB did not retain callbacks");
    ok(axiom_close(db)); axiom_destroy(db);
    require(atomic_load(&merge_state.destroyed) == 1 && atomic_load(&filter_state.destroyed) == 1 && atomic_load(&clock_state.destroyed) == 1, "callbacks not destroyed exactly once");
    require(atomic_load(&logger_state.destroyed) == 1, "logger not destroyed exactly once after final DB/options owner");
    require(nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS) == 0, "cleanup");
    puts("PASS C callbacks: merge/batch/transaction, copied output, failure propagation, compaction decisions, TTL clock, logger sinks, lifetime and reopen"); return 0;
}
