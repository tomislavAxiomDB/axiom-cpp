#ifndef RINNE_RT_H
#define RINNE_RT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void rinne_rt_init(void);
void rinne_rt_shutdown(void);

uint64_t rinne_halloc(size_t size);
void     rinne_hfree(uint64_t handle);
/* Caller-owned bounded workspace; context moves with its handle. This only
 * snapshots physical positions and orders items: it never frees a handle.
 * The caller relinquishes its own reference before calling ordinary hfree.
 * Concurrent relocation affects ordering effectiveness, never correctness. */
typedef struct rinne_free_item {
    uint64_t handle;
    uint64_t position;
    void* context;
} rinne_free_item;
void     rinne_prepare_frees(rinne_free_item* items, size_t count);
uint64_t rinne_hrealloc(uint64_t handle, size_t new_size);

size_t rinne_block_size(uint64_t handle);
/* Allocator-visible usable bytes selected for a request without allocating.
 * Pooled requests return their size-class width; large requests return their
 * committed-page width (reserved virtual tail is intentionally excluded). */
size_t rinne_request_block_size(size_t requested_size);
/* Resident handle-table bytes committed by each newly touched handle slot.
 * Callers use this instead of duplicating Rinne's private HandleEntry layout. */
size_t rinne_handle_entry_size(void);
void   rinne_trim(void);

void*  rinne_pin_and_translate_v14(uint64_t handle);
void   rinne_release_v14(uint64_t handle);

uint64_t rinne_halloc_init(const void* src, size_t len);
uint64_t rinne_absorb(void* ptr, size_t len);
bool     rinne_is_pool_addr(void* addr);

/* Diagnostic: print per-class slab/ghost/committed accounting, megapool
 * claim totals, and large-path cache counters to stderr. Read-only;
 * callable at any point (e.g. mid-benchmark). */
void rinne_dump_pool_stats(void);

typedef struct rinne_memory_stats {
    uint64_t struct_version;
    uint64_t active_slab_count;
    uint64_t active_slab_bytes;
    uint64_t ghost_slab_count;
    uint64_t ghost_slab_bytes;
    uint64_t recycled_slab_count;
    uint64_t recycled_slab_bytes;
    uint64_t megaslab_reserved_bytes;
    uint64_t megaslab_claimed_bytes;
    uint64_t megaslabs_with_claims;
    uint64_t meta_reserved_bytes;
    uint64_t meta_highwater_bytes;
    uint64_t handle_table_reserved_bytes;
    uint64_t handle_table_highwater_bytes;
    uint64_t handle_highwater;
    uint64_t handle_max_issued;
    uint64_t handle_live;
    uint64_t handle_peak_live;
    uint64_t handle_fresh_allocations;
    uint64_t handle_recycled_allocations;
    uint64_t handle_retirements;
    uint64_t pin_registry_reserved_bytes;
    uint64_t pin_registry_threads;
    uint64_t pin_table_mapped_bytes;
    uint64_t pin_table_mapped_count;
    uint64_t large_live_regions;
    uint64_t large_live_reserved_bytes;
    uint64_t large_cached_regions;
    uint64_t large_cached_reserved_bytes;
    uint64_t large_stack_reserved_bytes;
    uint64_t large_stack_highwater_bytes;
    uint64_t pool_object_bytes;
    uint64_t decommit_queue_bytes;
} rinne_memory_stats;

/* Complete logical allocator ledger. Exact resident bytes are reported by the
 * process smaps ledger using the rinne-* VMA names; the two views are kept
 * separate so logical ownership is never added to physical RSS twice. */
void rinne_get_memory_stats(rinne_memory_stats* out);

/* Compatibility summary derived from rinne_get_memory_stats:
 * slab_committed includes active plus not-yet-reclaimed ghost slabs;
 * hte_bytes is handle-table commit-on-touch high-water. */
void rinne_footprint(uint64_t* slab_committed, uint64_t* live_slabs,
                     uint64_t* hte_bytes);

#ifdef __cplusplus
}
#endif
#endif
