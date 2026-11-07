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
struct source_state { int index; const char* prefix; int fail; };
static axiom_status_t next(void* context, axiom_sst_record_t* record, int* end) {
    struct source_state* state = context; axiom_status_t status = {0};
    if (state->fail) { status.code = AXIOM_TIMED_OUT; strcpy(status.message, "source cancelled"); return status; }
    if (state->index++) { *end = 1; return status; }
    record->type = AXIOM_SST_PUT; record->key = str(state->prefix); record->value = str("external"); return status;
}
static axiom_status_t invalid_source(void* context, axiom_sst_record_t* record, int* end) {
    (void)context; (void)end; record->type = 100; record->key = str("bad"); axiom_status_t status = {0}; return status;
}
static axiom_status_t markers(void* context, axiom_sst_record_t* record, int* end) {
    int* index = context; axiom_status_t status = {0};
    if (*index == 0) { record->type = AXIOM_SST_DELETE; record->key = str("m/delete"); }
    else if (*index == 1) { record->type = AXIOM_SST_DELETE_RANGE; record->key = str("r/"); record->value = str("r0"); }
    else *end = 1;
    ++*index; return status;
}
struct visit_state { size_t calls; int fail; };
static axiom_status_t visit(void* context, uint32_t type, uint32_t family, axiom_slice_t key, axiom_slice_t value) {
    struct visit_state* state = context; axiom_status_t status = {0};
    ++state->calls; require(type == AXIOM_BATCH_PUT && family == 0 && key.size == 6 && value.size == 5, "batch visitor changed record");
    if (state->fail) status.code = AXIOM_TIMED_OUT;
    return status;
}
static void conditional_catalog(axiom_db_t* db) {
    uint64_t next_id = 0;
    uint32_t original = 0, replacement = 0;
    axiom_column_family_t *family = NULL, *replay = NULL;
    axiom_column_family_options_t* options = NULL;
    const axiom_slice_t invalid = {NULL, 1};
    code(axiom_column_family_ensure(NULL, str("conditional"), NULL, 1, &family), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_ensure(db, invalid, NULL, 1, &family), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_ensure(db, str("conditional"), NULL, 0, &family), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_ensure(db, str("conditional"), NULL, 1, NULL), AXIOM_INVALID_ARGUMENT);
    require(!family, "failed conditional creation returned a handle");
    ok(axiom_get_int_property(db, str("axiom.next-column-family-id"), &next_id));
    require(next_id && next_id <= UINT32_MAX, "next conditional id");
    ok(axiom_column_family_ensure(db, str("conditional"), NULL, (uint32_t)next_id, &family));
    ok(axiom_column_family_id(family, &original)); require(original == next_id, "conditional creation id");
    ok(axiom_put(db, NULL, family, str("kept"), str("value")));
    ok(axiom_column_family_ensure(db, str("conditional"), NULL, original, &replay));
    get(db, replay, "kept", "value"); axiom_column_family_destroy(replay); replay = NULL;
    ok(axiom_column_family_options_create(&options));
    ok(axiom_column_family_options_set_ttl_seconds(options, 1));
    code(axiom_column_family_ensure(db, str("conditional"), options, original, &replay), AXIOM_INVALID_ARGUMENT);
    require(!replay, "changed conditional options returned a handle");
    code(axiom_column_family_ensure_dropped(db, invalid, original), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_ensure_dropped(db, str("default"), 0), AXIOM_INVALID_ARGUMENT);
    code(axiom_column_family_ensure_dropped(db, str("wrong-name"), original), AXIOM_ABORTED);
    ok(axiom_column_family_ensure_dropped(db, str("conditional"), original));
    axiom_column_family_destroy(family); family = NULL;
    ok(axiom_column_family_create(db, str("conditional"), 0, &family));
    ok(axiom_column_family_id(family, &replacement)); require(replacement > original, "conditional id was reused");
    ok(axiom_put(db, NULL, family, str("kept"), str("replacement")));
    ok(axiom_column_family_ensure_dropped(db, str("conditional"), original));
    code(axiom_column_family_ensure(db, str("conditional"), NULL, original, &replay), AXIOM_ABORTED);
    require(!replay, "stale conditional create returned a replacement handle");
    get(db, family, "kept", "replacement");
    ok(axiom_column_family_ensure_dropped(db, str("conditional"), replacement));
    axiom_column_family_destroy(family); axiom_column_family_options_destroy(options);
}
int main(void) {
    char root[] = "/tmp/axiom-c-admin-XXXXXX", path[128], checkpoint[128], repository[128], restored[128], bundle[128], foreign_path[128];
    axiom_statistics_t* statistics = NULL;
    axiom_options_t* options = fixture(); axiom_db_t *db = NULL, *copy = NULL, *foreign = NULL;
    axiom_backup_engine_t* backup = NULL; axiom_backup_infos_t* list = NULL;
    axiom_ingestoptions_t* ingest = NULL; axiom_exportoptions_t* exporting = NULL; axiom_sstoptions_t* sst = NULL;
    axiom_checkpoint_info_t cp = {0}; axiom_backup_create_info_t first = {0}, second = {0};
    axiom_external_file_info_t info = {0}; axiom_backup_info_t bi = {0}; axiom_buffer_t out = {0}; uint64_t size = 0;
    require(mkdtemp(root) != NULL, "mkdtemp");
    snprintf(path, sizeof(path), "%s/db", root); snprintf(checkpoint, sizeof(checkpoint), "%s/checkpoint", root);
    snprintf(repository, sizeof(repository), "%s/backups", root); snprintf(restored, sizeof(restored), "%s/restored", root);
    snprintf(foreign_path, sizeof(foreign_path), "%s/foreign", root);
    code(axiom_resume(NULL), AXIOM_INVALID_ARGUMENT);
    ok(axiom_open(options, path, &db)); ok(axiom_open(options, foreign_path, &foreign));
    conditional_catalog(db);
    ok(axiom_resume(db));
    ok(axiom_put(db, NULL, NULL, str("key"), str("before")));
    ok(axiom_sync_wal(db));
    ok(axiom_checkpoint_create(db, checkpoint, &cp)); require(cp.files > 0, "checkpoint metadata empty");
    ok(axiom_checkpoint_verify(checkpoint));
    code(axiom_checkpoint_create(db, checkpoint, &cp), AXIOM_INVALID_ARGUMENT); require(cp.files == 0, "failed checkpoint output not cleared");
    ok(axiom_open(options, checkpoint, &copy)); get(copy, NULL, "key", "before"); ok(axiom_close(copy)); axiom_destroy(copy); copy = NULL;
    ok(axiom_backup_engine_open(repository, &backup));
    ok(axiom_backup_create(backup, db, &first)); require(first.backup.id && first.backup.files && first.backup.bytes, "backup metadata empty");
    ok(axiom_backup_verify(backup, first.backup.id));
    ok(axiom_backup_create(backup, db, &second)); require(second.backup.id != first.backup.id && second.reused_files > 0, "backup dedup missing");
    ok(axiom_backup_list(backup, &list)); require(axiom_backup_infos_count(list) == 2, "backup count");
    ok(axiom_backup_infos_at(list, 0, &bi)); require(bi.id == first.backup.id, "backup order/identity");
    code(axiom_backup_infos_at(list, 2, &bi), AXIOM_INVALID_ARGUMENT); require(bi.id == 0, "failed backup info not cleared");
    ok(axiom_backup_restore(backup, first.backup.id, restored));
    code(axiom_backup_restore(backup, first.backup.id, restored), AXIOM_INVALID_ARGUMENT);
    ok(axiom_open(options, restored, &copy)); get(copy, NULL, "key", "before");
    ok(axiom_put(copy, NULL, NULL, str("key"), str("restored-change"))); get(db, NULL, "key", "before");
    ok(axiom_backup_verify(backup, first.backup.id));
    ok(axiom_backup_delete(backup, first.backup.id)); ok(axiom_backup_garbage_collect(backup));
    ok(axiom_backup_infos_at(list, 0, &bi)); require(bi.id == first.backup.id, "backup list did not own copy");
    axiom_backup_infos_destroy(list); list = NULL;
    ok(axiom_backup_list(backup, &list)); require(axiom_backup_infos_count(list) == 1, "backup retention count");
    axiom_backup_engine_destroy(backup); backup = NULL;
    ok(axiom_backup_infos_at(list, 0, &bi)); require(bi.id == second.backup.id, "backup list retained repository lifetime"); axiom_backup_infos_destroy(list);
    ok(axiom_exportoptions_create(&exporting));
    { axiom_snapshot_t *snapshot = NULL, *wrong = NULL;
      ok(axiom_snapshot_create(db, &snapshot)); ok(axiom_exportoptions_set_snapshot(exporting, snapshot)); axiom_snapshot_destroy(snapshot);
      ok(axiom_put(db, NULL, NULL, str("key"), str("after")));
      snprintf(bundle, sizeof(bundle), "%s/export", root);
      ok(axiom_export_range(db, NULL, str("k"), str("l"), bundle, exporting, &info)); require(info.point_records == 1, "export count");
      ok(axiom_ingestoptions_create(&ingest)); ok(axiom_ingestoptions_set_lock_timeout_ms(ingest, 0));
      code(axiom_ingestoptions_set_lock_timeout_ms(ingest, -1), AXIOM_INVALID_ARGUMENT); ok(axiom_ingestoptions_set_no_wait(ingest, 1));
      ok(axiom_ingest_external_file(foreign, NULL, bundle, ingest)); get(foreign, NULL, "key", "before");
      ok(axiom_snapshot_create(foreign, &wrong)); ok(axiom_exportoptions_set_snapshot(exporting, wrong)); axiom_snapshot_destroy(wrong);
      snprintf(bundle, sizeof(bundle), "%s/foreign-export", root);
      code(axiom_export_range(db, NULL, str("k"), str("l"), bundle, exporting, &info), AXIOM_INVALID_ARGUMENT);
      require(info.point_records == 0, "foreign export returned metadata"); ok(axiom_exportoptions_set_snapshot(exporting, NULL)); }
    ok(axiom_sstoptions_create(&sst)); ok(axiom_sstoptions_set_column_family_id(sst, 0));
    ok(axiom_sstoptions_set_ttl_seconds(sst, 0)); ok(axiom_sstoptions_set_range_tombstone_byte_limit(sst, 1u << 20));
    { struct source_state source = {0, "a/external", 0}; axiom_sst_source_t input = {&source, next};
      snprintf(bundle, sizeof(bundle), "%s/sst", root); ok(axiom_sst_write(sst, bundle, input, &info));
      require(info.point_records == 1 && info.range_tombstones == 0, "SST counts"); ok(axiom_ingest_external_file(db, NULL, bundle, NULL)); get(db, NULL, "a/external", "external"); }
    { struct source_state states[] = {{0, "b/external", 0}, {0, "c/external", 0}};
      axiom_sst_source_t inputs[] = {{&states[0], next}, {&states[1], next}};
      snprintf(bundle, sizeof(bundle), "%s/parallel", root); ok(axiom_sst_write_parallel(sst, bundle, inputs, 2, &info));
      require(info.point_records == 2, "parallel SST count"); ok(axiom_ingest_external_file(db, NULL, bundle, NULL)); get(db, NULL, "b/external", "external"); get(db, NULL, "c/external", "external"); }
    ok(axiom_put(db, NULL, NULL, str("m/delete"), str("gone"))); ok(axiom_put(db, NULL, NULL, str("r/key"), str("gone")));
    { int index = 0; axiom_sst_source_t input = {&index, markers}; snprintf(bundle, sizeof(bundle), "%s/markers", root);
      ok(axiom_sst_write(sst, bundle, input, &info)); require(info.point_records == 1 && info.range_tombstones == 1, "marker metadata");
      ok(axiom_ingest_external_file(db, NULL, bundle, NULL)); code(axiom_get(db, NULL, NULL, str("m/delete"), &out), AXIOM_NOT_FOUND); code(axiom_get(db, NULL, NULL, str("r/key"), &out), AXIOM_NOT_FOUND); }
    { struct source_state state = {0, "error", 1}; axiom_sst_source_t source = {&state, next};
      snprintf(bundle, sizeof(bundle), "%s/error", root); code(axiom_sst_write(sst, bundle, source, &info), AXIOM_TIMED_OUT); require(!info.point_records, "failed SST retained metadata");
      code(axiom_ingest_external_file(db, NULL, bundle, NULL), AXIOM_CORRUPTION); }
    { axiom_sst_source_t source = {NULL, invalid_source}; snprintf(bundle, sizeof(bundle), "%s/invalid", root);
      code(axiom_sst_write(sst, bundle, source, &info), AXIOM_INVALID_ARGUMENT); }
    ok(axiom_flush(db)); ok(axiom_get_approximate_size(db, NULL, str("a"), str("z"), &size));
    { axiom_slice_t start = str("a"), end = str("z"); ok(axiom_compact_range(db, NULL, &start, &end)); }
    get(db, NULL, "key", "after");
    { axiom_writebatch_t *batch = NULL, *decoded = NULL; axiom_slice_t encoded = {0}; struct visit_state state = {0};
      ok(axiom_writebatch_create(db, &batch)); ok(axiom_writebatch_create(db, &decoded));
      ok(axiom_writebatch_put(batch, NULL, str("serial"), str("value")));
      ok(axiom_writebatch_data(batch, &encoded)); require(encoded.size == axiom_writebatch_byte_size(batch), "batch encoded size");
      ok(axiom_writebatch_set_contents(decoded, encoded)); ok(axiom_writebatch_iterate(decoded, visit, &state)); require(state.calls == 1, "batch visitor count");
      state.fail = 1; code(axiom_writebatch_iterate(decoded, visit, &state), AXIOM_TIMED_OUT);
      require(axiom_writebatch_set_contents(decoded, str("invalid")).code != AXIOM_OK && axiom_writebatch_count(decoded) == 1, "invalid batch import changed accepted program");
      axiom_writebatch_destroy(batch); ok(axiom_write(db, NULL, decoded)); axiom_writebatch_destroy(decoded); get(db, NULL, "serial", "value"); }
    { axiom_snapshot_t* snapshot = NULL; uint64_t boundary = 0, micros = 0;
      ok(axiom_snapshot_create(db, &snapshot)); ok(axiom_snapshot_read_before(snapshot, &boundary));
      ok(axiom_snapshot_read_time_micros(snapshot, &micros)); require(boundary > 0 && micros == 0, "snapshot metadata without TTL"); axiom_snapshot_destroy(snapshot); }
    ok(axiom_statistics_collect(db, &statistics));
    { axiom_slice_t invalid = {"a\0b", 3}; code(axiom_statistics_format_prometheus(statistics, invalid, &out), AXIOM_INVALID_ARGUMENT); }
    ok(axiom_begin_shutdown(db)); ok(axiom_begin_shutdown(db));
    code(axiom_sync_wal(db), AXIOM_SHUTDOWN_IN_PROGRESS); code(axiom_get(db, NULL, NULL, str("key"), &out), AXIOM_SHUTDOWN_IN_PROGRESS);
    code(axiom_checkpoint_create(db, NULL, &cp), AXIOM_SHUTDOWN_IN_PROGRESS);
    ok(axiom_close(db)); ok(axiom_close(db));
    code(axiom_resume(db), AXIOM_SHUTDOWN_IN_PROGRESS); axiom_destroy(db);
    ok(axiom_statistics_format_prometheus(statistics, str("C.fixture"), &out));
    require(out.size > 6 && !memcmp(out.data, "# HELP", 6), "statistics formatting after DB destruction");
    axiom_buffer_free(&out); axiom_statistics_destroy(statistics);
    ok(axiom_close(copy)); axiom_destroy(copy); ok(axiom_close(foreign)); axiom_destroy(foreign);
    axiom_ingestoptions_destroy(ingest); axiom_exportoptions_destroy(exporting); axiom_sstoptions_destroy(sst); axiom_options_destroy(options);
    require(nftw(root, remove_entry, 32, FTW_DEPTH | FTW_PHYS) == 0, "cleanup");
    puts("PASS C admin: checkpoint, backup/restore/retention, snapshot export, ingest, SST source callbacks, shutdown"); return 0;
}
