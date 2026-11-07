#ifndef AXIOM_C_H
#define AXIOM_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ABI version 1. All functions are C-callable; no C++ exceptions escape.
 * See docs/c_api.md for lifetime, concurrency and uncertain-commit contracts. */
#define AXIOM_C_API_VERSION 1
#define AXIOM_STATUS_MESSAGE_BYTES 256

enum axiom_code {
    AXIOM_OK = 0,
    AXIOM_NOT_FOUND = 1,
    AXIOM_CORRUPTION = 2,
    AXIOM_IO_ERROR = 3,
    AXIOM_INVALID_ARGUMENT = 4,
    AXIOM_BUSY = 5,
    AXIOM_TIMED_OUT = 6,
    AXIOM_ABORTED = 7,
    AXIOM_INCOMPLETE = 8,
    AXIOM_SHUTDOWN_IN_PROGRESS = 9,
    AXIOM_NOT_SUPPORTED = 10
};

/* Fixed size and allocation-free even when reporting allocation failure.
 * code is authoritative; message is NUL-terminated and may be truncated. */
typedef struct axiom_status {
    uint32_t code;
    char message[AXIOM_STATUS_MESSAGE_BYTES];
} axiom_status_t;

/* Borrowed bytes. NULL is permitted only when size == 0. */
typedef struct axiom_slice { const void* data; size_t size; } axiom_slice_t;
/* Owned bytes returned by Get/property. Release with axiom_buffer_free.
 * Initialize to {NULL, 0}; free before reusing as an output parameter. */
typedef struct axiom_buffer { void* data; size_t size; } axiom_buffer_t;
typedef struct axiom_result {
    axiom_status_t status;
    axiom_buffer_t value;
} axiom_result_t;

typedef struct axiom_options axiom_options_t;
typedef struct axiom_writeoptions axiom_writeoptions_t;
typedef struct axiom_readoptions axiom_readoptions_t;
typedef struct axiom_db axiom_db_t;
typedef struct axiom_column_family axiom_column_family_t;
typedef struct axiom_column_families axiom_column_families_t;
typedef struct axiom_snapshot axiom_snapshot_t;
typedef struct axiom_iterator axiom_iterator_t;
typedef struct axiom_writebatch axiom_writebatch_t;
typedef struct axiom_transactionoptions axiom_transactionoptions_t;
typedef struct axiom_transaction axiom_transaction_t;

uint32_t axiom_c_api_version(void);
void axiom_buffer_free(axiom_buffer_t* buffer);
void axiom_results_free(axiom_result_t* results, size_t count);

/* New options preserve the native public C++ defaults. Every setter is
 * explicit; Open validates the complete configuration. */
axiom_status_t axiom_options_create(axiom_options_t** out);
void axiom_options_destroy(axiom_options_t* options);
axiom_status_t axiom_options_load(axiom_options_t* options, const char* directory);
axiom_status_t axiom_options_set_create_if_missing(axiom_options_t*, int value);
axiom_status_t axiom_options_set_error_if_exists(axiom_options_t*, int value);
axiom_status_t axiom_options_set_disable_wal(axiom_options_t*, int value);
/* Runtime-only invariant policy: zero reports Corruption at policy-aware
 * boundaries; nonzero emits the diagnostic and aborts. Default is zero.
 * LoadOptions preserves it; OPTIONS never records it. */
axiom_status_t axiom_options_set_abort_on_invariant_violation(axiom_options_t*, int value);
axiom_status_t axiom_options_set_memory_budget_bytes(axiom_options_t*, size_t value);
axiom_status_t axiom_options_set_memtable_shards(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_adaptive_memtable_shards(axiom_options_t*, int value);
axiom_status_t axiom_options_set_memtable_bytes(axiom_options_t*, size_t value);
axiom_status_t axiom_options_set_flush_threads(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_compaction_threads(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_merge_partitions(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_k_l0(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_k_general(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_l0_generations(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_routing_bits(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_routing_lookahead_bits(axiom_options_t*, uint32_t value);
axiom_status_t axiom_options_set_routing_fill_target(axiom_options_t*, double value);
axiom_status_t axiom_options_set_align_small_records(axiom_options_t*, int value);
axiom_status_t axiom_options_set_ttl_seconds(axiom_options_t*, axiom_slice_t family_name, uint64_t seconds);

axiom_status_t axiom_writeoptions_create(axiom_writeoptions_t** out);
void axiom_writeoptions_destroy(axiom_writeoptions_t* options);
axiom_status_t axiom_writeoptions_set_sync(axiom_writeoptions_t*, int value);
axiom_status_t axiom_writeoptions_set_no_slowdown(axiom_writeoptions_t*, int value);
axiom_status_t axiom_writeoptions_set_lock_timeout_ms(axiom_writeoptions_t*, int64_t value);

axiom_status_t axiom_readoptions_create(axiom_readoptions_t** out);
void axiom_readoptions_destroy(axiom_readoptions_t* options);
/* Copies the registration; NULL clears it. The snapshot handle can then die. */
axiom_status_t axiom_readoptions_set_snapshot(axiom_readoptions_t*, const axiom_snapshot_t*);
/* Bounds are copied; NULL clears a bound, {NULL,0} is an actual empty bound.
 * Bounds are [lower, upper). A reversed interval is rejected at iterator creation. */
axiom_status_t axiom_readoptions_set_lower_bound(axiom_readoptions_t*, const axiom_slice_t*);
axiom_status_t axiom_readoptions_set_upper_bound(axiom_readoptions_t*, const axiom_slice_t*);
axiom_status_t axiom_readoptions_set_prefix_same_as_start(axiom_readoptions_t*, int value);

/* NULL options use native defaults. Directory is a NUL-terminated path.
 * Close is idempotent; destroy also closes, but discards close errors.
 * Synchronize close/destroy with all calls using this DB or its children.
 * Child handles may be destroyed after the DB handle; they retain lifetime,
 * but cannot perform DB operations once close has begun. */
axiom_status_t axiom_open(const axiom_options_t*, const char* directory, axiom_db_t** out);
axiom_status_t axiom_close(axiom_db_t* db);
void axiom_destroy(axiom_db_t* db);

/* NULL family in operations denotes the default family. A handle belongs to
 * exactly one open DB, including across close/reopen of the same directory. */
axiom_status_t axiom_column_family_create(axiom_db_t*, axiom_slice_t name, uint64_t ttl_seconds,
                                         axiom_column_family_t** out);
axiom_status_t axiom_column_family_get(axiom_db_t*, axiom_slice_t name, axiom_column_family_t** out);
axiom_status_t axiom_column_family_drop(axiom_db_t*, const axiom_column_family_t*);
void axiom_column_family_destroy(axiom_column_family_t*);
axiom_status_t axiom_column_family_id(const axiom_column_family_t*, uint32_t* out);
axiom_status_t axiom_column_family_name(const axiom_column_family_t*, axiom_slice_t* out);
axiom_status_t axiom_column_family_list(axiom_db_t*, axiom_column_families_t** out);
void axiom_column_families_destroy(axiom_column_families_t*);
size_t axiom_column_families_count(const axiom_column_families_t*);
/* Name borrows from the list; independent of the DB/CF handle lifetime. */
axiom_status_t axiom_column_families_at(const axiom_column_families_t*, size_t index,
                                      uint32_t* id, axiom_slice_t* name);

axiom_status_t axiom_put(axiom_db_t*, const axiom_writeoptions_t*, const axiom_column_family_t*,
                         axiom_slice_t key, axiom_slice_t value);
axiom_status_t axiom_delete(axiom_db_t*, const axiom_writeoptions_t*, const axiom_column_family_t*, axiom_slice_t key);
axiom_status_t axiom_delete_range(axiom_db_t*, const axiom_writeoptions_t*, const axiom_column_family_t*,
                                  axiom_slice_t begin, axiom_slice_t end);
axiom_status_t axiom_get(axiom_db_t*, const axiom_readoptions_t*, const axiom_column_family_t*,
                         axiom_slice_t key, axiom_buffer_t* out);
/* One consistent snapshot across all keys. families may be NULL (all default)
 * or contain NULL elements (default). Individual lookup/CF errors are in
 * results[i].status. The return status reports call-wide setup failure.
 * Every result is initialized even on setup failure; free with results_free. */
axiom_status_t axiom_multiget(axiom_db_t*, const axiom_readoptions_t*,
                              const axiom_column_family_t* const* families,
                              const axiom_slice_t* keys, size_t count, axiom_result_t* results);

/* A batch is bound to its creating DB; copied keys/values outlive callers.
 * Append errors leave its previously accepted operations intact. Write is
 * one atomic commit across families; failure before admission publishes none.
 * I/O/Incomplete errors can have an uncertain outcome (see docs). */
axiom_status_t axiom_writebatch_create(axiom_db_t*, axiom_writebatch_t** out);
void axiom_writebatch_destroy(axiom_writebatch_t*);
axiom_status_t axiom_writebatch_clear(axiom_writebatch_t*);
size_t axiom_writebatch_count(const axiom_writebatch_t*);
axiom_status_t axiom_writebatch_put(axiom_writebatch_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_slice_t value);
axiom_status_t axiom_writebatch_delete(axiom_writebatch_t*, const axiom_column_family_t*, axiom_slice_t key);
axiom_status_t axiom_writebatch_delete_range(axiom_writebatch_t*, const axiom_column_family_t*, axiom_slice_t begin, axiom_slice_t end);
axiom_status_t axiom_write(axiom_db_t*, const axiom_writeoptions_t*, const axiom_writebatch_t*);

axiom_status_t axiom_snapshot_create(axiom_db_t*, axiom_snapshot_t** out);
void axiom_snapshot_destroy(axiom_snapshot_t*);

axiom_status_t axiom_iterator_create(axiom_db_t*, const axiom_readoptions_t*,
                                     const axiom_column_family_t*, axiom_iterator_t** out);
void axiom_iterator_destroy(axiom_iterator_t*);
axiom_status_t axiom_iterator_seek(axiom_iterator_t*, axiom_slice_t key);
axiom_status_t axiom_iterator_seek_for_prev(axiom_iterator_t*, axiom_slice_t key);
axiom_status_t axiom_iterator_seek_to_first(axiom_iterator_t*);
axiom_status_t axiom_iterator_seek_to_last(axiom_iterator_t*);
axiom_status_t axiom_iterator_next(axiom_iterator_t*);
axiom_status_t axiom_iterator_prev(axiom_iterator_t*);
/* End of iteration is valid==0 with status OK; Next/Prev require valid==1. */
int axiom_iterator_valid(const axiom_iterator_t*);
axiom_status_t axiom_iterator_status(const axiom_iterator_t*);
/* Borrowed until reposition/destroy. No value is returned for invalid iterators. */
axiom_status_t axiom_iterator_key(const axiom_iterator_t*, axiom_slice_t* out);
axiom_status_t axiom_iterator_value(const axiom_iterator_t*, axiom_slice_t* out);

axiom_status_t axiom_flush(axiom_db_t*);
axiom_status_t axiom_get_int_property(axiom_db_t*, axiom_slice_t name, uint64_t* out);
axiom_status_t axiom_get_property(axiom_db_t*, axiom_slice_t name, axiom_buffer_t* out);


/* Native transactions own one fixed snapshot and private writes. A transaction
 * has one caller at a time. Destroy rolls back unfinished work. A committed or
 * rolled-back handle cannot be reused. Failed commits preserve native state;
 * IOError/Incomplete never establish rollback. There is no transactional
 * DeleteRange in the native engine; the API does not pretend to provide it. */
enum axiom_transaction_mode { AXIOM_TRANSACTION_OPTIMISTIC = 0, AXIOM_TRANSACTION_PESSIMISTIC = 1 };
axiom_status_t axiom_transactionoptions_create(axiom_transactionoptions_t** out);
void axiom_transactionoptions_destroy(axiom_transactionoptions_t*);
axiom_status_t axiom_transactionoptions_set_mode(axiom_transactionoptions_t*, uint32_t mode);
axiom_status_t axiom_transactionoptions_set_lock_timeout_ms(axiom_transactionoptions_t*, int64_t value);
axiom_status_t axiom_transactionoptions_set_serializable(axiom_transactionoptions_t*, int value);
axiom_status_t axiom_transaction_begin(axiom_db_t*, const axiom_writeoptions_t*,
                                       const axiom_transactionoptions_t*, axiom_transaction_t** out);
void axiom_transaction_destroy(axiom_transaction_t*);
axiom_status_t axiom_transaction_put(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_slice_t value);
axiom_status_t axiom_transaction_insert(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_slice_t value);
axiom_status_t axiom_transaction_merge(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_slice_t operand);
axiom_status_t axiom_transaction_delete(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key);
axiom_status_t axiom_transaction_get(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_buffer_t* out);
axiom_status_t axiom_transaction_get_for_update(axiom_transaction_t*, const axiom_column_family_t*, axiom_slice_t key, axiom_buffer_t* out);
axiom_status_t axiom_transaction_track_for_update(axiom_transaction_t*, const axiom_column_family_t*,
                                                  const axiom_slice_t* keys, size_t count);
/* Advanced derived writes: caller already owns all conflicts through tracked
 * keys, and keys here must not duplicate any other pending writes. Values are
 * not visible to this transaction's reads. Same native contract as PutUntracked. */
axiom_status_t axiom_transaction_put_untracked(axiom_transaction_t*, const axiom_column_family_t*,
                                               const axiom_slice_t* keys, const axiom_slice_t* values, size_t count);
axiom_status_t axiom_transaction_multiget(axiom_transaction_t*, const axiom_column_family_t* const* families,
                                          const axiom_slice_t* keys, size_t count, axiom_result_t* results);
axiom_status_t axiom_transaction_multiget_for_update(axiom_transaction_t*, const axiom_column_family_t* const* families,
                                                     const axiom_slice_t* keys, size_t count, axiom_result_t* results);
/* Captures pending writes at creation; survives commit/rollback/transaction
 * destruction. Read options may set bounds/prefix, but no explicit snapshot. */
axiom_status_t axiom_transaction_iterator_create(axiom_transaction_t*, const axiom_readoptions_t*,
                                                 const axiom_column_family_t*, axiom_iterator_t** out);
axiom_status_t axiom_transaction_require_empty_range(axiom_transaction_t*, const axiom_column_family_t*,
                                                     axiom_slice_t lower, axiom_slice_t upper);
axiom_status_t axiom_transaction_require_empty_range_unless_put(axiom_transaction_t*, const axiom_column_family_t*,
                                                                axiom_slice_t lower, axiom_slice_t upper, axiom_slice_t restored_key);
axiom_status_t axiom_transaction_set_savepoint(axiom_transaction_t*);
axiom_status_t axiom_transaction_rollback_to_savepoint(axiom_transaction_t*);
axiom_status_t axiom_transaction_commit(axiom_transaction_t*);
/* Rollback also releases native state after DB close and is idempotent. */
axiom_status_t axiom_transaction_rollback(axiom_transaction_t*);

axiom_status_t axiom_merge(axiom_db_t*, const axiom_writeoptions_t*, const axiom_column_family_t*,
                           axiom_slice_t key, axiom_slice_t operand);
axiom_status_t axiom_writebatch_merge(axiom_writebatch_t*, const axiom_column_family_t*,
                                      axiom_slice_t key, axiom_slice_t operand);
/* sequence is UINT64_MAX on failure. Returned bytes have normal Get ownership. */
axiom_status_t axiom_get_with_sequence(axiom_db_t*, const axiom_readoptions_t*, const axiom_column_family_t*,
                                       axiom_slice_t key, axiom_buffer_t* out, uint64_t* sequence);

/* BeginShutdown is concurrent-safe while the DB handle remains alive; it stops
 * new operations but does not join workers. Drain callers, then Close. SyncWAL
 * makes the observed WAL prefix durable without adding a mutation or sequence. */
axiom_status_t axiom_begin_shutdown(axiom_db_t*);
axiom_status_t axiom_sync_wal(axiom_db_t*);
/* Explicit recovery acknowledgment. BUSY while failed background owners are
 * active; success clears only a fully recovered background error. WAL,
 * terminal and uncertain publication errors cannot be cleared by Resume. */
axiom_status_t axiom_resume(axiom_db_t*);

typedef struct axiom_ingestoptions axiom_ingestoptions_t;
typedef struct axiom_exportoptions axiom_exportoptions_t;
typedef struct axiom_sstoptions axiom_sstoptions_t;
typedef struct axiom_backup_engine axiom_backup_engine_t;
typedef struct axiom_backup_infos axiom_backup_infos_t;
typedef struct axiom_column_family_options axiom_column_family_options_t;
typedef struct axiom_merge_operator axiom_merge_operator_t;
typedef struct axiom_compaction_filter axiom_compaction_filter_t;
typedef struct axiom_clock axiom_clock_t;

typedef struct axiom_checkpoint_info { uint64_t files, linked_files, copied_bytes; } axiom_checkpoint_info_t;
typedef struct axiom_external_file_info { uint64_t point_records, range_tombstones, data_bytes; } axiom_external_file_info_t;
typedef struct axiom_backup_info { uint64_t id, files, bytes; } axiom_backup_info_t;
typedef struct axiom_backup_create_info {
    axiom_backup_info_t backup;
    uint64_t copied_bytes, reused_files, reused_bytes;
} axiom_backup_create_info_t;

/* Destinations must not exist. Information outputs are optional and zeroed on
 * failure. Verify a sealed checkpoint before opening it for further writes. */
axiom_status_t axiom_checkpoint_create(axiom_db_t*, const char* directory, axiom_checkpoint_info_t*);
axiom_status_t axiom_checkpoint_verify(const char* directory);
axiom_status_t axiom_backup_engine_open(const char* directory, axiom_backup_engine_t** out);
void axiom_backup_engine_destroy(axiom_backup_engine_t*);
axiom_status_t axiom_backup_create(axiom_backup_engine_t*, axiom_db_t*, axiom_backup_create_info_t*);
axiom_status_t axiom_backup_list(const axiom_backup_engine_t*, axiom_backup_infos_t** out);
void axiom_backup_infos_destroy(axiom_backup_infos_t*);
size_t axiom_backup_infos_count(const axiom_backup_infos_t*);
axiom_status_t axiom_backup_infos_at(const axiom_backup_infos_t*, size_t index, axiom_backup_info_t* out);
axiom_status_t axiom_backup_verify(const axiom_backup_engine_t*, uint64_t id);
axiom_status_t axiom_backup_restore(const axiom_backup_engine_t*, uint64_t id, const char* directory);
axiom_status_t axiom_backup_delete(axiom_backup_engine_t*, uint64_t id);
axiom_status_t axiom_backup_garbage_collect(axiom_backup_engine_t*);

axiom_status_t axiom_ingestoptions_create(axiom_ingestoptions_t** out);
void axiom_ingestoptions_destroy(axiom_ingestoptions_t*);
axiom_status_t axiom_ingestoptions_set_lock_timeout_ms(axiom_ingestoptions_t*, int64_t);
axiom_status_t axiom_ingestoptions_set_no_wait(axiom_ingestoptions_t*, int);
axiom_status_t axiom_ingest_external_file(axiom_db_t*, const axiom_column_family_t*, const char* directory,
                                         const axiom_ingestoptions_t*);
axiom_status_t axiom_exportoptions_create(axiom_exportoptions_t** out);
void axiom_exportoptions_destroy(axiom_exportoptions_t*);
axiom_status_t axiom_exportoptions_set_snapshot(axiom_exportoptions_t*, const axiom_snapshot_t*);
/* NULL clears the destination id override. */
axiom_status_t axiom_exportoptions_set_destination_family_id(axiom_exportoptions_t*, const uint32_t* id);
/* Exports live values, not tombstones; destination range must be empty or
 * deleted before ingestion. TTL-family export is not supported natively. */
axiom_status_t axiom_export_range(axiom_db_t*, const axiom_column_family_t*, axiom_slice_t begin, axiom_slice_t end,
                                 const char* directory, const axiom_exportoptions_t*, axiom_external_file_info_t*);
/* On-disk page estimate; does not count unflushed memory. */
axiom_status_t axiom_get_approximate_size(axiom_db_t*, const axiom_column_family_t*, axiom_slice_t begin,
                                         axiom_slice_t end, uint64_t* bytes);
/* NULL bound pointer means unbounded; actual physical work may extend beyond
 * the requested [begin,end) interval because runs/cohorts are indivisible. */
axiom_status_t axiom_compact_range(axiom_db_t*, const axiom_column_family_t*,
                                  const axiom_slice_t* begin, const axiom_slice_t* end);

enum axiom_sst_record_type { AXIOM_SST_PUT = 0, AXIOM_SST_DELETE = 1, AXIOM_SST_DELETE_RANGE = 2 };
typedef struct axiom_sst_record { uint32_t type; axiom_slice_t key, value; } axiom_sst_record_t;
/* Return one record or set *end nonzero. Record bytes survive until the next
 * invocation of this same source. Context is borrowed for the whole Write. */
typedef axiom_status_t (*axiom_sst_next_fn)(void* context, axiom_sst_record_t* record, int* end);
typedef struct axiom_sst_source { void* context; axiom_sst_next_fn next; } axiom_sst_source_t;
axiom_status_t axiom_sstoptions_create(axiom_sstoptions_t** out);
void axiom_sstoptions_destroy(axiom_sstoptions_t*);
axiom_status_t axiom_sstoptions_set_column_family_id(axiom_sstoptions_t*, uint32_t);
axiom_status_t axiom_sstoptions_set_ttl_seconds(axiom_sstoptions_t*, uint64_t);
axiom_status_t axiom_sstoptions_set_range_tombstone_byte_limit(axiom_sstoptions_t*, size_t);
axiom_status_t axiom_sstoptions_set_clock(axiom_sstoptions_t*, const axiom_clock_t*);
axiom_status_t axiom_sst_write(const axiom_sstoptions_t*, const char* directory,
                              axiom_sst_source_t source, axiom_external_file_info_t*);
/* Sources are independent and may run concurrently. Each is ordered; every
 * key/range end in a source must order before the next source's first key. */
axiom_status_t axiom_sst_write_parallel(const axiom_sstoptions_t*, const char* directory,
                                       const axiom_sst_source_t* sources, size_t count, axiom_external_file_info_t*);

/* Callback state transfers only on successful create. Destroy callback runs
 * exactly once after the last handle/options/DB reference. A NULL destroy
 * leaves state ownership with the caller. Callbacks must be thread safe;
 * merge/filter callbacks must not reenter the DB. Names are stable persisted
 * format identities, copied by create, and must match on reopen.
 * Emit exactly once for successful merge/change-value; the bytes are copied
 * immediately. Do not retain emitter/context or borrowed input slices. */
typedef void (*axiom_callback_destroy_fn)(void* context);
typedef axiom_status_t (*axiom_emit_fn)(void* output, axiom_slice_t bytes);
typedef axiom_status_t (*axiom_partial_merge_fn)(void* context, axiom_slice_t key,
    axiom_slice_t older, axiom_slice_t newer, axiom_emit_fn emit, void* output);
typedef axiom_status_t (*axiom_full_merge_fn)(void* context, axiom_slice_t key,
    const axiom_slice_t* existing, axiom_slice_t operand, axiom_emit_fn emit, void* output);
axiom_status_t axiom_merge_operator_create(const char* name, void* context, axiom_callback_destroy_fn destroy,
    axiom_partial_merge_fn partial, axiom_full_merge_fn full, axiom_merge_operator_t** out);
void axiom_merge_operator_destroy(axiom_merge_operator_t*);
enum axiom_filter_decision { AXIOM_FILTER_KEEP = 0, AXIOM_FILTER_REMOVE = 1, AXIOM_FILTER_CHANGE_VALUE = 2 };
typedef axiom_status_t (*axiom_filter_fn)(void* context, uint64_t sequence, int bottommost,
    axiom_slice_t key, axiom_slice_t value, uint32_t* decision, axiom_emit_fn emit, void* output);
axiom_status_t axiom_compaction_filter_create(const char* name, void* context, axiom_callback_destroy_fn destroy,
    axiom_filter_fn filter, axiom_compaction_filter_t** out);
void axiom_compaction_filter_destroy(axiom_compaction_filter_t*);
/* Clock and destroy callbacks must not throw. Clock returns UTC microseconds
 * since Unix epoch and must use the same epoch across reopen. */
typedef uint64_t (*axiom_clock_now_fn)(void* context);
axiom_status_t axiom_clock_create(void* context, axiom_callback_destroy_fn destroy,
                                  axiom_clock_now_fn now, axiom_clock_t** out);
void axiom_clock_destroy(axiom_clock_t*);
/* NULL callback removes the registration or selects the system clock. */
axiom_status_t axiom_options_set_merge_operator(axiom_options_t*, axiom_slice_t family, const axiom_merge_operator_t*);
axiom_status_t axiom_options_set_compaction_filter(axiom_options_t*, axiom_slice_t family, const axiom_compaction_filter_t*);
axiom_status_t axiom_options_set_clock(axiom_options_t*, const axiom_clock_t*);
axiom_status_t axiom_column_family_options_create(axiom_column_family_options_t** out);
void axiom_column_family_options_destroy(axiom_column_family_options_t*);
axiom_status_t axiom_column_family_options_set_merge_operator(axiom_column_family_options_t*, const axiom_merge_operator_t*);
axiom_status_t axiom_column_family_options_set_compaction_filter(axiom_column_family_options_t*, const axiom_compaction_filter_t*);
axiom_status_t axiom_column_family_options_set_ttl_seconds(axiom_column_family_options_t*, uint64_t);
axiom_status_t axiom_column_family_create_with_options(axiom_db_t*, axiom_slice_t name,
    const axiom_column_family_options_t*, axiom_column_family_t** out);
/* Conditional catalog recovery. expected_id must be nonzero. Ensure creates
 * only the next unused id or returns the exact live name/id/options; successful
 * replay completes its catalog durability barrier. A completed drop for the
 * old id never removes a replacement family with the same name. These are
 * database-local primitives: the caller must persist its intent/request token
 * and serialize its own administrative protocol. NULL options use defaults. */
axiom_status_t axiom_column_family_ensure(axiom_db_t*, axiom_slice_t name,
    const axiom_column_family_options_t*, uint32_t expected_id, axiom_column_family_t** out);
axiom_status_t axiom_column_family_ensure_dropped(axiom_db_t*, axiom_slice_t name, uint32_t expected_id);

/* Batch serialization contains native family ids. Import is explicit data
 * transfer: ids are interpreted in the destination batch's DB. Invalid bytes
 * leave the batch unchanged. Exported bytes borrow until mutation/destruction. */
enum axiom_batch_record_type { AXIOM_BATCH_PUT = 1, AXIOM_BATCH_DELETE = 2, AXIOM_BATCH_DELETE_RANGE = 3, AXIOM_BATCH_MERGE = 4 };
size_t axiom_writebatch_byte_size(const axiom_writebatch_t*);
axiom_status_t axiom_writebatch_data(const axiom_writebatch_t*, axiom_slice_t* out);
axiom_status_t axiom_writebatch_set_contents(axiom_writebatch_t*, axiom_slice_t encoded);
typedef axiom_status_t (*axiom_batch_visit_fn)(void* context, uint32_t type, uint32_t family_id,
                                             axiom_slice_t key, axiom_slice_t value_or_end);
/* Visitor borrows bytes for the call, must not mutate the batch, and stops on
 * its first error. Context is borrowed for this Iterate call only. */
axiom_status_t axiom_writebatch_iterate(const axiom_writebatch_t*, axiom_batch_visit_fn, void* context);
/* Snapshot metadata is available after DB close. Sequence is exclusive.
 * Native time is zero when no TTL family requires a captured clock. */
axiom_status_t axiom_snapshot_read_before(const axiom_snapshot_t*, uint64_t* out);
axiom_status_t axiom_snapshot_read_time_micros(const axiom_snapshot_t*, uint64_t* out);

/* Cold diagnostic samples; collect periodically, never for every request.
 * The returned independent snapshot may be formatted after DB destruction. */
typedef struct axiom_statistics axiom_statistics_t;
axiom_status_t axiom_statistics_collect(axiom_db_t*, axiom_statistics_t** out);
void axiom_statistics_destroy(axiom_statistics_t*);
/* Instance must be valid UTF-8 without NUL; empty omits the instance label.
 * Prometheus text 0.0.4 is returned as owned, non-NUL-terminated bytes. */
axiom_status_t axiom_statistics_format_prometheus(const axiom_statistics_t*, axiom_slice_t instance, axiom_buffer_t* out);

/* Runtime-only diagnostic sinks. File logs require an explicit off-device OS
 * path for raw databases; no automatic DB-directory log is created. Errors
 * are diagnostic failures, never evidence that a database write rolled back. */
typedef struct axiom_logger axiom_logger_t;
enum axiom_log_level { AXIOM_LOG_ERROR = 0, AXIOM_LOG_WARN = 1, AXIOM_LOG_INFO = 2, AXIOM_LOG_DEBUG = 3, AXIOM_LOG_TRACE = 4 };
typedef axiom_status_t (*axiom_logger_write_fn)(void* context, uint32_t level,
                                              axiom_slice_t component, axiom_slice_t message);
typedef axiom_status_t (*axiom_logger_flush_fn)(void* context);
/* Same ownership transfer as other callbacks; write is required, flush may be
 * NULL. Callbacks must be thread-safe, must not reenter the emitting DB, and
 * must not retain borrowed message bytes. Native Logger contains exceptions. */
axiom_status_t axiom_logger_create(uint32_t maximum_level, void* context, axiom_callback_destroy_fn destroy,
                                   axiom_logger_write_fn write, axiom_logger_flush_fn flush, axiom_logger_t** out);
axiom_status_t axiom_logger_create_stderr(uint32_t maximum_level, axiom_logger_t** out);
/* max_file_bytes/max_files are required; max_files includes the active file.
 * Parent directory must exist. Native exclusive sidecar lock/rotation semantics
 * apply; file I/O failure is sticky until the sink is recreated. */
axiom_status_t axiom_logger_create_rotating_file(const char* absolute_path, uint64_t max_file_bytes,
                                                uint32_t max_files, uint32_t maximum_level, axiom_logger_t** out);
void axiom_logger_destroy(axiom_logger_t*);
const char* axiom_log_level_name(uint32_t level);
int axiom_logger_enabled(const axiom_logger_t*, uint32_t level);
axiom_status_t axiom_logger_maximum_level(const axiom_logger_t*, uint32_t* out);
axiom_status_t axiom_logger_set_maximum_level(axiom_logger_t*, uint32_t level);
axiom_status_t axiom_logger_failure_count(const axiom_logger_t*, uint64_t* out);
axiom_status_t axiom_logger_log(axiom_logger_t*, uint32_t level, axiom_slice_t component, axiom_slice_t message);
axiom_status_t axiom_logger_flush(axiom_logger_t*);
/* NULL restores native default diagnostics. OPTIONS loading preserves this
 * runtime registration; logger configuration is never written to OPTIONS. */
axiom_status_t axiom_options_set_logger(axiom_options_t*, const axiom_logger_t*);

#ifdef __cplusplus
}
#endif
#endif
