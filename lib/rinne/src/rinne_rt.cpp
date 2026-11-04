#include "rinne_rt.h"
#include "pool_allocator.h"
#include "handle_table.h"
#include "decommit_queue.h"
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <fcntl.h>

static axiom::PoolAllocator* g_pool = nullptr;
static void (*g_libc_free)(void*) = nullptr;
static void* (*g_libc_realloc)(void*, size_t) = nullptr;

static inline axiom::PoolAllocator& pool();

extern "C" {
void* rinne_hte_base = nullptr;
}

static inline axiom::PoolAllocator& pool() {
    if (__builtin_expect(!g_pool, 0)) {
        g_pool = new axiom::PoolAllocator();
        rinne_hte_base = g_pool->handle_table().get_arena();
    }
    return *g_pool;
}

__attribute__((constructor(101)))
static void rinne_early_init() {
    pool();
    void* libc = dlopen("/lib/x86_64-linux-gnu/libc.so.6",
                         RTLD_NOLOAD | RTLD_LAZY);
    if (libc) {
        g_libc_free = (void(*)(void*))dlsym(libc, "free");
        g_libc_realloc = (void*(*)(void*, size_t))dlsym(libc, "realloc");
    } else {
        g_libc_free = (void(*)(void*))dlsym(RTLD_NEXT, "free");
        g_libc_realloc = (void*(*)(void*, size_t))dlsym(RTLD_NEXT, "realloc");
    }
}

static constexpr uint64_t HB = 0x8000000000000000ULL;
static inline bool ish(uint64_t v) { return (int64_t)v < 0; }
static inline uint32_t hid(uint64_t h) { return uint32_t((h >> 32) & 0x7FFFFFFFU); }
static inline uint32_t hoff(uint64_t h) { return uint32_t(h); }

extern "C" {

void rinne_rt_init(void) { pool(); }
void rinne_rt_shutdown(void) { delete g_pool; g_pool = nullptr; }

uint64_t rinne_halloc(size_t sz) {
    auto h = pool().Allocate(sz);
    return h ? (uint64_t(h) << 32) | HB : 0;
}

static int diag_fd() {
    static int fd = -1;
    if (fd < 0) fd = open("/tmp/rinne-diag.log", O_WRONLY|O_CREAT|O_APPEND, 0644);
    return fd;
}

void rinne_hfree(uint64_t h) {
    if (!h) return;
    if (!ish(h)) {
        bool is_pool = rinne_is_pool_addr((void*)(uintptr_t)h);
        char buf[256];
        int n = snprintf(buf, sizeof(buf),
            "[rinne_hfree] NON-HANDLE free: 0x%lx  pool=%d  caller=%p\n",
            (unsigned long)h, is_pool, __builtin_return_address(0));
        int fd = diag_fd();
        if (fd >= 0) ::write(fd, buf, n);
        if (is_pool) {
            const char msg[] = "FATAL: freeing pool address as libc pointer!\n";
            if (fd >= 0) ::write(fd, msg, sizeof(msg)-1);
            __builtin_trap();
        }
        g_libc_free((void*)(uintptr_t)h);
        return;
    }
    pool().Deallocate(hid(h));
}

void rinne_prepare_frees(rinne_free_item* items, size_t count) {
    if (count == 0) return;
    auto& allocator = pool();
    for (size_t i = 0; i < count; ++i)
        if (ish(items[i].handle)) allocator.PrefetchForDeallocate(hid(items[i].handle));
    for (size_t i = 0; i < count; ++i) {
        uint64_t packed = 0;
        const auto h = items[i].handle;
        // Read each sort key once. A concurrent relocation may make this
        // snapshot stale, but must never change std::sort's comparator order.
        items[i].position = ish(h) && allocator.handle_table().try_load(hid(h), &packed)
            ? packed : UINT64_MAX;
    }
    std::sort(items, items + count, [](const auto& a, const auto& b) {
        return a.position < b.position;
    });
}

uint64_t rinne_hrealloc(uint64_t h, size_t sz) {
    if (!h) return rinne_halloc(sz);
    if (!ish(h)) { auto* p = g_libc_realloc((void*)(uintptr_t)h, sz); return p ? (uint64_t)(uintptr_t)p : 0; }
    auto nh = pool().Reallocate(hid(h), sz);
    return nh ? (uint64_t(nh) << 32) | HB : 0;
}

size_t rinne_block_size(uint64_t h) {
    if (!h || !ish(h)) {
        if (h) {
            bool is_pool = rinne_is_pool_addr((void*)(uintptr_t)h);
            char buf[256];
            int n = snprintf(buf, sizeof(buf),
                "[rinne_block_size] NON-HANDLE: 0x%lx  pool=%d  caller=%p\n",
                (unsigned long)h, is_pool, __builtin_return_address(0));
            int fd = diag_fd();
            if (fd >= 0) ::write(fd, buf, n);
        }
        return 0;
    }
    return pool().GetBlockSize(hid(h));
}
size_t rinne_request_block_size(size_t requested_size) {
    const std::uint32_t ci =
        axiom::PoolHandleWord::smallest_class_at_least(requested_size);
    if (ci != 0)
        return axiom::PoolHandleWord::block_size_for_class(ci);
    if (requested_size == 0 || requested_size > SIZE_MAX - 4095u) return 0;
    return (requested_size + 4095u) & ~size_t{4095u};
}
size_t rinne_handle_entry_size(void) { return sizeof(HandleEntry); }
void rinne_trim(void) { pool().TrimMemory(); }

void rinne_get_memory_stats(rinne_memory_stats* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->struct_version = 1;
    if (!g_pool) return;

    const auto memory = g_pool->GetMemoryStats();
    const HandleTable& handles = g_pool->handle_table();
    const std::uint64_t max_issued = handles.max_issued_handle();
    const std::uint64_t raw_hte = max_issued == 0 ? 0 :
        (max_issued + 1) * static_cast<std::uint64_t>(sizeof(HandleEntry));

    out->active_slab_count = memory.active_slab_count;
    out->active_slab_bytes = memory.active_slab_bytes;
    out->ghost_slab_count = memory.ghost_slab_count;
    out->ghost_slab_bytes = memory.ghost_slab_bytes;
    out->recycled_slab_count = memory.recycled_slab_count;
    out->recycled_slab_bytes = memory.recycled_slab_bytes;
    out->megaslab_reserved_bytes = memory.megaslab_reserved_bytes;
    out->megaslab_claimed_bytes = memory.megaslab_claimed_bytes;
    out->megaslabs_with_claims = memory.megaslabs_with_claims;
    out->meta_reserved_bytes = memory.meta_reserved_bytes;
    out->meta_highwater_bytes = memory.meta_highwater_bytes;
    out->handle_table_reserved_bytes = HandleTable::ARENA_SIZE;
    out->handle_table_highwater_bytes = (raw_hte + 4095) & ~uint64_t{4095};
    out->handle_highwater = handles.high_water();
    out->handle_max_issued = max_issued;
    out->handle_live = handles.live_handles();
    out->handle_peak_live = handles.peak_live_handles();
    out->handle_fresh_allocations = handles.fresh_allocations();
    out->handle_recycled_allocations = handles.recycled_allocations();
    out->handle_retirements = handles.retired_handles();
    out->pin_registry_reserved_bytes = PinRegistry::REGISTRY_VIRT_SIZE;
    out->pin_registry_threads = g_pool->pin_registry().thread_count();
    out->pin_table_mapped_bytes = PinTable::mapped_bytes();
    out->pin_table_mapped_count = PinTable::mapped_tables();
    out->large_live_regions = memory.large_live_regions;
    out->large_live_reserved_bytes = memory.large_live_reserved_bytes;
    out->large_cached_regions = memory.large_cached_regions;
    out->large_cached_reserved_bytes = memory.large_cached_reserved_bytes;
    out->large_stack_reserved_bytes = memory.large_stack_reserved_bytes;
    out->large_stack_highwater_bytes = memory.large_stack_highwater_bytes;
    out->pool_object_bytes = sizeof(*g_pool);
    out->decommit_queue_bytes = sizeof(axiom::DecommitQueue);
}

void rinne_footprint(uint64_t* slab_committed, uint64_t* live_slabs,
                     uint64_t* hte_bytes) {
    rinne_memory_stats stats{};
    rinne_get_memory_stats(&stats);
    if (slab_committed)
        *slab_committed = stats.active_slab_bytes + stats.ghost_slab_bytes;
    if (live_slabs)
        *live_slabs = stats.active_slab_count + stats.ghost_slab_count;
    if (hte_bytes) *hte_bytes = stats.handle_table_highwater_bytes;
}

#ifdef RINNE_PIN_DIAG
static uint64_t g_pin_by_class[256] = {};
static uint64_t g_pin_fast_by_class[256] = {};
static uint64_t g_pin_slow_by_class[256] = {};
static uint64_t g_pin_nonowner[256] = {};
static uint64_t g_pin_total_count = 0;
#endif

__attribute__((destructor))
static void dump_slab_stats() {
    if (!g_pool) return;
#ifdef RINNE_PIN_DIAG
    fprintf(stderr, "[PinDist] total_pins=%lu\n", g_pin_total_count);
    fprintf(stderr, "[PinDist] class | block_sz | pins       | fast       | slow       | nonowner   | %%total\n");
    for (uint32_t ci = 1; ci < 255; ci++) {
        if (g_pin_by_class[ci] == 0) continue;
        size_t blksz = axiom::PoolHandleWord::block_size_for_class(ci);
        double pct = g_pin_total_count > 0 ? 100.0 * g_pin_by_class[ci] / g_pin_total_count : 0;
        fprintf(stderr, "[PinDist]  %3u  | %6zu   | %10lu | %10lu | %10lu | %10lu | %5.1f%%\n",
            ci, blksz, g_pin_by_class[ci], g_pin_fast_by_class[ci],
            g_pin_slow_by_class[ci], g_pin_nonowner[ci], pct);
    }
#endif

    fprintf(stderr, "[SlabStats] class | block_sz | base | frontier | gap\n");
    for (uint32_t ci = 1; ci < 255; ci++) {
        auto d = g_pool->GetDiag(ci);
        uint64_t frontier = g_pool->sc_frontier(ci);
        if (frontier == 0) continue;
        size_t blksz = axiom::PoolHandleWord::block_size_for_class(ci);
        uint64_t gap = frontier > d.slab_base_index ? frontier - d.slab_base_index : 0;
        fprintf(stderr, "[SlabStats]  %3u  | %6zu   | %4lu | %8lu | %3lu\n",
            ci, blksz, d.slab_base_index, frontier, gap);
    }
}

// ── v14: biased pin/release ──────────────────────────────────────
//
// local_pins in HandleEntry: [63:32] owner_tid, [31:0] pin_count.
// Same cache line as packed + addr_rc. Zero extra cache misses.
// Owner thread: plain store (non-base) or XCHG (base slab).
// Non-owner thread: atomic rc_acquire/rc_release on addr_rc.

static inline uint32_t my_tid() { return rinne_thread_id(); }

static constexpr uint64_t LP_TID_SHIFT = 32;
static constexpr uint64_t LP_COUNT_MASK = 0xFFFFFFFFULL;

static inline bool needs_xchg(uint32_t ci, uint64_t slab) {
    uint64_t info = pool().class_info(ci);
    uint64_t base = info & 0x7FFFFFFFFFFFFFFFULL;
    bool active = info >> 63;
    return slab <= base && active;
}

// Translate-only: for handles already pinned by the caller.
void* rinne_translate_only(uint64_t h) {
    if (!ish(h)) return (void*)(uintptr_t)h;
    auto* arena = reinterpret_cast<HandleEntry*>(rinne_hte_base);
    uint32_t id = hid(h);
    uint64_t arc = arena[id].addr_rc.load(std::memory_order_acquire);
    return reinterpret_cast<uint8_t*>(arc & ADDR_MASK) + hoff(h);
}

// Cold path: first pin or non-owner. Full logic with all checks.
__attribute__((noinline, cold))
static void* rinne_pin_cold(uint64_t h) {
    HandleEntry* arena = pool().handle_table().get_arena();
    uint32_t id = hid(h);
    HandleEntry& e = arena[id];

#ifndef RINNE_NO_BIAS
    uint64_t lp = e.local_pins.load(std::memory_order_relaxed);
    uint32_t owner = static_cast<uint32_t>(lp >> LP_TID_SHIFT);

    if (owner == my_tid()) {
        uint64_t new_lp = lp + 1;

        uint64_t packed = e.packed.load(std::memory_order_acquire);
        uint32_t ci = axiom::PoolHandleWord::size_class(packed);
        uint64_t slab = axiom::PoolHandleWord::slab_index(packed);

        if (__builtin_expect(needs_xchg(ci, slab), 0)) {
            e.local_pins.exchange(new_lp, std::memory_order_acq_rel);
            packed = e.packed.load(std::memory_order_acquire);
            if (__builtin_expect(packed & HandleTable::LOCK_BIT, 0)) {
                e.local_pins.exchange(lp, std::memory_order_acq_rel);
                goto atomic_fallback;
            }
        } else {
            e.local_pins.store(new_lp, std::memory_order_relaxed);
            // Re-load packed AFTER the pin store — the pre-store load can
            // predate a relocator's LOCK and would miss it entirely. The
            // signal fence stops the compiler sinking the store below this
            // load; the remaining hardware StoreLoad reorder (pin store
            // still in our buffer while the relocator checks pins) is
            // closed by the relocator's membarrier after it takes LOCK:
            // either we see its LOCK here and back off, or our store
            // predates its membarrier and it sees our pin.
            std::atomic_signal_fence(std::memory_order_seq_cst);
            packed = e.packed.load(std::memory_order_acquire);
            if (__builtin_expect(packed & HandleTable::LOCK_BIT, 0)) {
                // Release, as in rinne_release_v14: this restores a count the
                // relocator may read before it copies.
                e.local_pins.store(lp, std::memory_order_release);
                goto atomic_fallback;
            }
        }

        uint64_t arc = e.addr_rc.load(std::memory_order_acquire);
        return reinterpret_cast<uint8_t*>(arc & ADDR_MASK) + hoff(h);
    }

#endif  // RINNE_NO_BIAS
atomic_fallback:
    {
        HandleTable& ht = pool().handle_table();
        for (;;) {
            uint64_t packed = e.packed.load(std::memory_order_acquire);
            if (packed & HandleTable::LOCK_BIT) {
                rinne_spin_pause();
                continue;
            }
            (void)ht.rc_acquire(id);
            packed = e.packed.load(std::memory_order_acquire);
            if (!(packed & HandleTable::LOCK_BIT)) {
                // Re-read the address AFTER the LOCK recheck: rc_acquire's
                // return value can predate a relocation that completed
                // between our fetch_add and this recheck (that relocation's
                // addr store is visible here — its packed unlock-store is
                // what this acquire load read). From this point our held rc
                // forbids any further move, so the fresh read is stable.
                uint64_t arc = e.addr_rc.load(std::memory_order_acquire);
                return reinterpret_cast<uint8_t*>(arc & ADDR_MASK) + hoff(h);
            }
            ht.rc_release(id);
            rinne_spin_pause();
        }
    }
}

// Hot path: tiny function, handles nested pins with zero register saves.
void* rinne_pin_and_translate_v14(uint64_t h) {
    if (!ish(h)) return (void*)(uintptr_t)h;

    auto* arena = reinterpret_cast<HandleEntry*>(rinne_hte_base);
    if (__builtin_expect(!arena, 0)) return rinne_pin_cold(h);
#ifdef RINNE_NO_BIAS
    return rinne_pin_cold(h);
#endif
    uint32_t id = hid(h);
    uint64_t lp = arena[id].local_pins.load(std::memory_order_relaxed);

    if (__builtin_expect((uint32_t)(lp >> LP_TID_SHIFT) == my_tid()
                         && (uint32_t)(lp & LP_COUNT_MASK) > 0, 1)) {
        arena[id].local_pins.store(lp + 1, std::memory_order_relaxed);
        uint64_t arc = arena[id].addr_rc.load(std::memory_order_acquire);
        return reinterpret_cast<uint8_t*>(arc & ADDR_MASK) + hoff(h);
    }

    return rinne_pin_cold(h);
}

__attribute__((noinline, cold))
static void rinne_release_cold(uint64_t h) {
    uint32_t id = hid(h);
    HandleTable& ht = pool().handle_table();
    bool was_last = ht.rc_release(id);
    if (was_last)
        pool().TryRelocateOnRelease(id);
}

void rinne_release_v14(uint64_t h) {
    if (!ish(h)) return;

    auto* arena = reinterpret_cast<HandleEntry*>(rinne_hte_base);
    if (__builtin_expect(!arena, 0)) { rinne_release_cold(h); return; }
#ifdef RINNE_NO_BIAS
    rinne_release_cold(h); return;
#endif
    uint32_t id = hid(h);
    uint64_t lp = arena[id].local_pins.load(std::memory_order_relaxed);

    if (__builtin_expect((uint32_t)(lp >> LP_TID_SHIFT) == my_tid()
                         && (uint32_t)(lp & LP_COUNT_MASK) > 0, 1)) {
        // Release: a relocator that reads this count (acquire, in
        // is_handle_pinned / drainGhostSlabs) and then copies the block must
        // see every write made under the pin. x86-64 gives this to a plain
        // store already; the release says so in C++ (same instruction).
        arena[id].local_pins.store(lp - 1, std::memory_order_release);
        if ((uint32_t)(lp & LP_COUNT_MASK) == 1)
            pool().TryRelocateOnRelease(id);
        return;
    }

    rinne_release_cold(h);
}

// Diagnostic: per-class active-slab accounting plus the complete allocator
// ledger while the pool is live. Retired ghosts have already been removed
// from class metadata, so their exact count and bytes come from the ghost
// queue counters instead of being inferred from slab_base_index.
void rinne_dump_pool_stats(void) {
    if (!g_pool) { fprintf(stderr, "[PoolStats] (no pool)\n"); return; }
    auto& p = pool();

    fprintf(stderr,
        "[PoolStats] class | block_sz | base | frontier | active_slabs | slab_mmap_B | active_MB\n");
    for (uint32_t ci = 1; ci <= 255; ci++) {
        auto d = p.GetDiag(ci);
        auto cs = p.sc_committed_slabs(ci);
        if (cs.below_base + cs.at_or_above == 0) continue;
        const size_t active_slabs = cs.below_base + cs.at_or_above;
        const size_t active_bytes = active_slabs * d.mmap_bytes_per_slab;
        size_t blksz = (ci == 255) ? 0 : axiom::PoolHandleWord::block_size_for_class(ci);
        fprintf(stderr,
            "[PoolStats]  %3u  | %6zu   | %4lu | %8lu | %12zu | %9zu | %8.2f\n",
            ci, blksz, d.slab_base_index, p.sc_frontier(ci),
            active_slabs, d.mmap_bytes_per_slab,
            active_bytes / (1024.0 * 1024.0));
    }

    const auto memory = p.GetMemoryStats();
    rinne_memory_stats stats{};
    rinne_get_memory_stats(&stats);
    fprintf(stderr,
        "[PoolStats] LEDGER active_slabs=%lu active_bytes=%lu "
        "ghost_slabs=%lu ghost_bytes=%lu recycled_slabs=%lu "
        "recycled_bytes=%lu megaslabs_with_claims=%lu "
        "megaslab_claimed_bytes=%lu meta_highwater_bytes=%lu "
        "handle_table_highwater_bytes=%lu handle_live=%lu "
        "handle_peak_live=%lu pin_threads=%lu pin_table_mapped_bytes=%lu "
        "large_live_regions=%lu large_live_reserved_bytes=%lu "
        "large_cached_regions=%lu large_cached_reserved_bytes=%lu\n",
        (unsigned long)memory.active_slab_count,
        (unsigned long)memory.active_slab_bytes,
        (unsigned long)memory.ghost_slab_count,
        (unsigned long)memory.ghost_slab_bytes,
        (unsigned long)memory.recycled_slab_count,
        (unsigned long)memory.recycled_slab_bytes,
        (unsigned long)memory.megaslabs_with_claims,
        (unsigned long)memory.megaslab_claimed_bytes,
        (unsigned long)memory.meta_highwater_bytes,
        (unsigned long)stats.handle_table_highwater_bytes,
        (unsigned long)stats.handle_live,
        (unsigned long)stats.handle_peak_live,
        (unsigned long)stats.pin_registry_threads,
        (unsigned long)stats.pin_table_mapped_bytes,
        (unsigned long)memory.large_live_regions,
        (unsigned long)memory.large_live_reserved_bytes,
        (unsigned long)memory.large_cached_regions,
        (unsigned long)memory.large_cached_reserved_bytes);
    fprintf(stderr,
        "[PoolStats] large: cache_hits=%lu cache_misses=%lu realloc_inplace=%lu realloc_cross_tier=%lu\n",
        p.large_diag_.cache_hits.load(), p.large_diag_.cache_misses.load(),
        p.large_diag_.realloc_inplace.load(), p.large_diag_.realloc_cross_tier.load());
}

uint64_t rinne_halloc_init(const void* src, size_t len) {
    auto h = pool().AllocateInit(len, src, len);
    return h ? (uint64_t(h) << 32) | HB : 0;
}

uint64_t rinne_absorb(void* ptr, size_t len) {
    if (!ptr) return 0;
    uint64_t h = rinne_halloc_init(ptr, len);
    if (!h) return (uint64_t)(uintptr_t)ptr;
    g_libc_free(ptr);
    return h;
}

bool rinne_is_pool_addr(void* addr) {
    if (!addr) return false;
    auto& mp = pool().megapool();
    uintptr_t a = (uintptr_t)addr;
    for (int i = 0; i < mp.kNumMegaslabs; i++) {
        uintptr_t base = (uintptr_t)mp.bases[i];
        if (!base) continue;
        if (a >= base && a < base + mp.kMegaslabSize)
            return true;
    }
    return false;
}

// ── writev/readv interception ────────────────────────────────────
// Kernel syscalls dereference iov_base pointers inside struct iovec.
// The pass can't instrument kernel-side dereferences, so we translate
// handle-addressed iov_base values at the call boundary.

ssize_t rinne_writev(int fd, const struct iovec *iov, int iovcnt) {
    struct { uint64_t handle; int idx; } pins[128];
    int npins = 0;
    for (int i = 0; i < iovcnt; i++) {
        uint64_t v = (uint64_t)(uintptr_t)iov[i].iov_base;
        if (ish(v)) {
            void *real = rinne_pin_and_translate_v14(v);
            const_cast<struct iovec*>(iov)[i].iov_base = real;
            if (npins < 128)
                pins[npins++] = {v, i};
        }
    }
    ssize_t ret = syscall(SYS_writev, fd, iov, iovcnt);
    for (int i = 0; i < npins; i++) {
        const_cast<struct iovec*>(iov)[pins[i].idx].iov_base =
            (void*)(uintptr_t)pins[i].handle;
        rinne_release_v14(pins[i].handle);
    }
    return ret;
}

ssize_t rinne_readv(int fd, const struct iovec *iov, int iovcnt) {
    struct { uint64_t handle; int idx; } pins[128];
    int npins = 0;
    for (int i = 0; i < iovcnt; i++) {
        uint64_t v = (uint64_t)(uintptr_t)iov[i].iov_base;
        if (ish(v)) {
            void *real = rinne_pin_and_translate_v14(v);
            const_cast<struct iovec*>(iov)[i].iov_base = real;
            if (npins < 128)
                pins[npins++] = {v, i};
        }
    }
    ssize_t ret = syscall(SYS_readv, fd, iov, iovcnt);
    for (int i = 0; i < npins; i++) {
        const_cast<struct iovec*>(iov)[pins[i].idx].iov_base =
            (void*)(uintptr_t)pins[i].handle;
        rinne_release_v14(pins[i].handle);
    }
    return ret;
}

} // extern "C"
