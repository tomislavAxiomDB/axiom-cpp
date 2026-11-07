/* Axiom RocksDB C API subset. Select this include root explicitly; do not
 * link this library and librocksdb into the same process. Axiom database files
 * are not RocksDB files. See docs/rocksdb_c_compatibility.md for the exact
 * supported subset and differences. Function signatures follow RocksDB c.h
 * (Facebook/LevelDB authors, Apache-2.0/BSD); implementation is independent. */
#ifndef AXIOM_ROCKSDB_COMPAT_C_H
#define AXIOM_ROCKSDB_COMPAT_C_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct rocksdb_t rocksdb_t;
typedef struct rocksdb_options_t rocksdb_options_t;
typedef struct rocksdb_readoptions_t rocksdb_readoptions_t;
typedef struct rocksdb_writeoptions_t rocksdb_writeoptions_t;
typedef struct rocksdb_flushoptions_t rocksdb_flushoptions_t;
typedef struct rocksdb_column_family_handle_t rocksdb_column_family_handle_t;
typedef struct rocksdb_snapshot_t rocksdb_snapshot_t;
typedef struct rocksdb_iterator_t rocksdb_iterator_t;
typedef struct rocksdb_pinnableslice_t rocksdb_pinnableslice_t;
typedef struct rocksdb_writebatch_t rocksdb_writebatch_t;
typedef struct rocksdb_checkpoint_t rocksdb_checkpoint_t;
enum { rocksdb_no_compression = 0, rocksdb_snappy_compression = 1, rocksdb_zlib_compression = 2, rocksdb_bz2_compression = 3, rocksdb_lz4_compression = 4, rocksdb_lz4hc_compression = 5, rocksdb_xpress_compression = 6, rocksdb_zstd_compression = 7 };

rocksdb_t* rocksdb_open(
    const rocksdb_options_t* options, const char* name, char** errptr);
rocksdb_t* rocksdb_open_for_read_only(
    const rocksdb_options_t* options, const char* name,
    unsigned char error_if_wal_file_exists, char** errptr);
rocksdb_t* rocksdb_open_as_secondary(
    const rocksdb_options_t* options, const char* name,
    const char* secondary_path, char** errptr);
rocksdb_t* rocksdb_open_column_families(
    const rocksdb_options_t* options, const char* name, int num_column_families,
    const char* const* column_family_names,
    const rocksdb_options_t* const* column_family_options,
    rocksdb_column_family_handle_t** column_family_handles, char** errptr);
void rocksdb_close(rocksdb_t* db);
void rocksdb_destroy_db(
    const rocksdb_options_t* options, const char* name, char** errptr);
void rocksdb_repair_db(
    const rocksdb_options_t* options, const char* name, char** errptr);
void rocksdb_put(
    rocksdb_t* db, const rocksdb_writeoptions_t* options, const char* key,
    size_t keylen, const char* val, size_t vallen, char** errptr);
void rocksdb_put_cf(
    rocksdb_t* db, const rocksdb_writeoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* key,
    size_t keylen, const char* val, size_t vallen, char** errptr);
void rocksdb_delete(
    rocksdb_t* db, const rocksdb_writeoptions_t* options, const char* key,
    size_t keylen, char** errptr);
void rocksdb_delete_cf(
    rocksdb_t* db, const rocksdb_writeoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* key,
    size_t keylen, char** errptr);
void rocksdb_delete_range_cf(
    rocksdb_t* db, const rocksdb_writeoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* start_key,
    size_t start_key_len, const char* end_key, size_t end_key_len,
    char** errptr);
void rocksdb_merge(
    rocksdb_t* db, const rocksdb_writeoptions_t* options, const char* key,
    size_t keylen, const char* val, size_t vallen, char** errptr);
void rocksdb_merge_cf(
    rocksdb_t* db, const rocksdb_writeoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* key,
    size_t keylen, const char* val, size_t vallen, char** errptr);
char* rocksdb_get(
    rocksdb_t* db, const rocksdb_readoptions_t* options, const char* key,
    size_t keylen, size_t* vallen, char** errptr);
char* rocksdb_get_cf(
    rocksdb_t* db, const rocksdb_readoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* key,
    size_t keylen, size_t* vallen, char** errptr);
void rocksdb_multi_get(
    rocksdb_t* db, const rocksdb_readoptions_t* options, size_t num_keys,
    const char* const* keys_list, const size_t* keys_list_sizes,
    char** values_list, size_t* values_list_sizes, char** errs);
void rocksdb_multi_get_cf(
    rocksdb_t* db, const rocksdb_readoptions_t* options,
    const rocksdb_column_family_handle_t* const* column_families,
    size_t num_keys, const char* const* keys_list,
    const size_t* keys_list_sizes, char** values_list,
    size_t* values_list_sizes, char** errs);
rocksdb_pinnableslice_t* rocksdb_get_pinned(
    rocksdb_t* db, const rocksdb_readoptions_t* options, const char* key,
    size_t keylen, char** errptr);
rocksdb_pinnableslice_t* rocksdb_get_pinned_cf(
    rocksdb_t* db, const rocksdb_readoptions_t* options,
    rocksdb_column_family_handle_t* column_family, const char* key,
    size_t keylen, char** errptr);
void rocksdb_pinnableslice_destroy(
    rocksdb_pinnableslice_t* v);
const char* rocksdb_pinnableslice_value(
    const rocksdb_pinnableslice_t* t, size_t* vlen);
void rocksdb_write(
    rocksdb_t* db, const rocksdb_writeoptions_t* options,
    rocksdb_writebatch_t* batch, char** errptr);
rocksdb_column_family_handle_t*
rocksdb_create_column_family(rocksdb_t* db,
                             const rocksdb_options_t* column_family_options,
                             const char* column_family_name, char** errptr);
void rocksdb_drop_column_family(
    rocksdb_t* db, rocksdb_column_family_handle_t* handle, char** errptr);
rocksdb_column_family_handle_t*
rocksdb_get_default_column_family_handle(rocksdb_t* db);
void rocksdb_column_family_handle_destroy(
    rocksdb_column_family_handle_t*);
uint32_t
rocksdb_column_family_handle_get_id(rocksdb_column_family_handle_t* handle);
char* rocksdb_column_family_handle_get_name(
    rocksdb_column_family_handle_t* handle, size_t* name_len);
char** rocksdb_list_column_families(
    const rocksdb_options_t* options, const char* name, size_t* lencf,
    char** errptr);
void rocksdb_list_column_families_destroy(
    char** list, size_t len);
const rocksdb_snapshot_t* rocksdb_create_snapshot(
    rocksdb_t* db);
void rocksdb_release_snapshot(
    rocksdb_t* db, const rocksdb_snapshot_t* snapshot);
uint64_t
rocksdb_snapshot_get_sequence_number(const rocksdb_snapshot_t* snapshot);
rocksdb_iterator_t* rocksdb_create_iterator(
    rocksdb_t* db, const rocksdb_readoptions_t* options);
rocksdb_iterator_t* rocksdb_create_iterator_cf(
    rocksdb_t* db, const rocksdb_readoptions_t* options,
    rocksdb_column_family_handle_t* column_family);
void rocksdb_create_iterators(
    rocksdb_t* db, rocksdb_readoptions_t* opts,
    rocksdb_column_family_handle_t** column_families,
    rocksdb_iterator_t** iterators, size_t size, char** errptr);
void rocksdb_iter_destroy(rocksdb_iterator_t*);
unsigned char rocksdb_iter_valid(
    const rocksdb_iterator_t*);
void rocksdb_iter_seek_to_first(rocksdb_iterator_t*);
void rocksdb_iter_seek_to_last(rocksdb_iterator_t*);
void rocksdb_iter_seek(rocksdb_iterator_t*,
                                                  const char* k, size_t klen);
void rocksdb_iter_seek_for_prev(rocksdb_iterator_t*,
                                                           const char* k,
                                                           size_t klen);
void rocksdb_iter_next(rocksdb_iterator_t*);
void rocksdb_iter_prev(rocksdb_iterator_t*);
const char* rocksdb_iter_key(
    const rocksdb_iterator_t*, size_t* klen);
const char* rocksdb_iter_value(
    const rocksdb_iterator_t*, size_t* vlen);
void rocksdb_iter_get_error(
    const rocksdb_iterator_t*, char** errptr);
void rocksdb_iter_refresh(
    const rocksdb_iterator_t* iter, char** errptr);
char* rocksdb_property_value(rocksdb_t* db,
                                                        const char* propname);
int rocksdb_property_int(rocksdb_t* db,
                                                    const char* propname,
                                                    uint64_t* out_val);
char* rocksdb_property_value_cf(
    rocksdb_t* db, rocksdb_column_family_handle_t* column_family,
    const char* propname);
int rocksdb_property_int_cf(
    rocksdb_t* db, rocksdb_column_family_handle_t* column_family,
    const char* propname, uint64_t* out_val);
void rocksdb_flush(
    rocksdb_t* db, const rocksdb_flushoptions_t* options, char** errptr);
void rocksdb_flush_cf(
    rocksdb_t* db, const rocksdb_flushoptions_t* options,
    rocksdb_column_family_handle_t* column_family, char** errptr);
void rocksdb_flush_wal(rocksdb_t* db,
                                                  unsigned char sync,
                                                  char** errptr);
void rocksdb_compact_range(rocksdb_t* db,
                                                      const char* start_key,
                                                      size_t start_key_len,
                                                      const char* limit_key,
                                                      size_t limit_key_len);
void rocksdb_compact_range_cf(
    rocksdb_t* db, rocksdb_column_family_handle_t* column_family,
    const char* start_key, size_t start_key_len, const char* limit_key,
    size_t limit_key_len);
rocksdb_checkpoint_t*
rocksdb_checkpoint_object_create(rocksdb_t* db, char** errptr);
void rocksdb_checkpoint_create(
    rocksdb_checkpoint_t* checkpoint, const char* checkpoint_dir,
    uint64_t log_size_for_flush, char** errptr);
void rocksdb_checkpoint_object_destroy(
    rocksdb_checkpoint_t* checkpoint);
rocksdb_options_t* rocksdb_options_create(void);
void rocksdb_options_destroy(rocksdb_options_t*);
rocksdb_options_t* rocksdb_options_create_copy(
    rocksdb_options_t*);
void rocksdb_options_set_create_if_missing(
    rocksdb_options_t*, unsigned char);
void rocksdb_options_set_error_if_exists(
    rocksdb_options_t*, unsigned char);
void
rocksdb_options_set_create_missing_column_families(rocksdb_options_t*,
                                                   unsigned char);
void rocksdb_options_set_paranoid_checks(
    rocksdb_options_t*, unsigned char);
void rocksdb_options_set_compression(
    rocksdb_options_t*, int);
void rocksdb_options_set_write_buffer_size(
    rocksdb_options_t*, size_t);
void rocksdb_options_set_max_open_files(
    rocksdb_options_t*, int);
void rocksdb_options_increase_parallelism(
    rocksdb_options_t* opt, int total_threads);
void rocksdb_options_optimize_level_style_compaction(
    rocksdb_options_t* opt, uint64_t memtable_memory_budget);
void rocksdb_options_set_max_background_jobs(
    rocksdb_options_t*, int);
void rocksdb_options_set_max_write_buffer_number(
    rocksdb_options_t*, int);
rocksdb_readoptions_t* rocksdb_readoptions_create(
    void);
void rocksdb_readoptions_destroy(
    rocksdb_readoptions_t*);
void rocksdb_readoptions_set_snapshot(
    rocksdb_readoptions_t*, const rocksdb_snapshot_t*);
void rocksdb_readoptions_set_iterate_lower_bound(
    rocksdb_readoptions_t*, const char* key, size_t keylen);
void rocksdb_readoptions_set_iterate_upper_bound(
    rocksdb_readoptions_t*, const char* key, size_t keylen);
void rocksdb_readoptions_set_prefix_same_as_start(
    rocksdb_readoptions_t*, unsigned char);
void rocksdb_readoptions_set_verify_checksums(
    rocksdb_readoptions_t*, unsigned char);
void rocksdb_readoptions_set_fill_cache(
    rocksdb_readoptions_t*, unsigned char);
void rocksdb_readoptions_set_total_order_seek(
    rocksdb_readoptions_t*, unsigned char);
void rocksdb_readoptions_set_tailing(
    rocksdb_readoptions_t*, unsigned char);
void rocksdb_readoptions_set_read_tier(
    rocksdb_readoptions_t*, int);
void rocksdb_readoptions_set_ignore_range_deletions(
    rocksdb_readoptions_t*, unsigned char);
rocksdb_writeoptions_t* rocksdb_writeoptions_create(
    void);
void rocksdb_writeoptions_destroy(
    rocksdb_writeoptions_t*);
void rocksdb_writeoptions_set_sync(
    rocksdb_writeoptions_t*, unsigned char);
unsigned char rocksdb_writeoptions_get_sync(
    rocksdb_writeoptions_t*);
void rocksdb_writeoptions_disable_WAL(
    rocksdb_writeoptions_t* opt, int disable);
unsigned char rocksdb_writeoptions_get_disable_WAL(
    rocksdb_writeoptions_t* opt);
void rocksdb_writeoptions_set_no_slowdown(
    rocksdb_writeoptions_t*, unsigned char);
unsigned char rocksdb_writeoptions_get_no_slowdown(
    rocksdb_writeoptions_t*);
void
rocksdb_writeoptions_set_ignore_missing_column_families(rocksdb_writeoptions_t*,
                                                        unsigned char);
rocksdb_flushoptions_t* rocksdb_flushoptions_create(
    void);
void rocksdb_flushoptions_destroy(
    rocksdb_flushoptions_t*);
void rocksdb_flushoptions_set_wait(
    rocksdb_flushoptions_t*, unsigned char);
rocksdb_writebatch_t* rocksdb_writebatch_create(
    void);
rocksdb_writebatch_t* rocksdb_writebatch_create_from(
    const char* rep, size_t size);
void rocksdb_writebatch_destroy(
    rocksdb_writebatch_t*);
void rocksdb_writebatch_clear(rocksdb_writebatch_t*);
int rocksdb_writebatch_count(rocksdb_writebatch_t*);
void rocksdb_writebatch_put(rocksdb_writebatch_t*,
                                                       const char* key,
                                                       size_t klen,
                                                       const char* val,
                                                       size_t vlen);
void rocksdb_writebatch_put_cf(
    rocksdb_writebatch_t*, rocksdb_column_family_handle_t* column_family,
    const char* key, size_t klen, const char* val, size_t vlen);
void rocksdb_writebatch_merge(rocksdb_writebatch_t*,
                                                         const char* key,
                                                         size_t klen,
                                                         const char* val,
                                                         size_t vlen);
void rocksdb_writebatch_merge_cf(
    rocksdb_writebatch_t*, rocksdb_column_family_handle_t* column_family,
    const char* key, size_t klen, const char* val, size_t vlen);
void rocksdb_writebatch_delete(rocksdb_writebatch_t*,
                                                          const char* key,
                                                          size_t klen);
void rocksdb_writebatch_delete_cf(
    rocksdb_writebatch_t*, rocksdb_column_family_handle_t* column_family,
    const char* key, size_t klen);
void rocksdb_writebatch_delete_range(
    rocksdb_writebatch_t* b, const char* start_key, size_t start_key_len,
    const char* end_key, size_t end_key_len);
void rocksdb_writebatch_delete_range_cf(
    rocksdb_writebatch_t* b, rocksdb_column_family_handle_t* column_family,
    const char* start_key, size_t start_key_len, const char* end_key,
    size_t end_key_len);
void rocksdb_writebatch_iterate(
    rocksdb_writebatch_t*, void* state,
    void (*put)(void*, const char* k, size_t klen, const char* v, size_t vlen),
    void (*deleted)(void*, const char* k, size_t klen));
void rocksdb_writebatch_iterate_cf(
    rocksdb_writebatch_t*, void* state,
    void (*put_cf)(void*, uint32_t cfid, const char* k, size_t klen,
                   const char* v, size_t vlen),
    void (*deleted_cf)(void*, uint32_t cfid, const char* k, size_t klen),
    void (*merge_cf)(void*, uint32_t cfid, const char* k, size_t klen,
                     const char* v, size_t vlen));
const char* rocksdb_writebatch_data(
    rocksdb_writebatch_t*, size_t* size);
void rocksdb_writebatch_set_save_point(
    rocksdb_writebatch_t*);
void rocksdb_writebatch_rollback_to_save_point(
    rocksdb_writebatch_t*, char** errptr);
void rocksdb_writebatch_pop_save_point(
    rocksdb_writebatch_t*, char** errptr);
void rocksdb_free(void* ptr);

/* Axiom extensions: load recorded engine settings without guessing a mapping
 * from RocksDB tuning knobs; inspect failures from void-returning batch APIs. */
void axiom_rocksdb_options_load(rocksdb_options_t*, const char* directory, char** errptr);
void axiom_rocksdb_writebatch_get_error(const rocksdb_writebatch_t*, char** errptr);
#ifdef __cplusplus
}
#endif
#endif
