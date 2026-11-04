#include <cstdlib>
#include "pool_allocator.h"
#include "decommit_queue.h"
#include "vma_name.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <pthread.h>

#if defined(__x86_64__) || defined(__i386__)
#include <emmintrin.h>
#endif

#include <unistd.h>

#ifdef POOL_DIAG
#include <chrono>
static inline std::uint64_t diag_now_ns() {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}
#define DIAG_TIMER_START() std::uint64_t _diag_t0 = diag_now_ns()
#define DIAG_TIMER_ADD(counter) (counter).fetch_add(diag_now_ns() - _diag_t0, std::memory_order_relaxed)
#else
#define DIAG_TIMER_START() ((void)0)
#define DIAG_TIMER_ADD(counter) ((void)0)
#endif

static void nt_copy(void* __restrict dst, const void* __restrict src, std::size_t n) {
#ifdef USE_NT_COPY
#if defined(__clang__)
    auto* d = static_cast<std::uint64_t*>(dst);
    auto* s = static_cast<const std::uint64_t*>(src);
    std::size_t count = n / sizeof(std::uint64_t);
    for (std::size_t i = 0; i < count; ++i) {
        std::uint64_t v = __builtin_nontemporal_load(s + i);
        __builtin_nontemporal_store(v, d + i);
    }
#elif defined(__x86_64__) || defined(__i386__)
    auto* d = reinterpret_cast<__m128i*>(dst);
    auto* s = reinterpret_cast<const __m128i*>(src);
    std::size_t chunks = n / 16;
    for (std::size_t i = 0; i < chunks; ++i)
        _mm_stream_si128(d + i, _mm_load_si128(s + i));
    _mm_sfence();
#else
    std::memcpy(dst, src, n);
#endif
#else
    std::memcpy(dst, src, n);
#endif
}

#include <malloc.h>
#include <sys/mman.h>

namespace axiom {

// ─── compaction epoch + membarrier ───────────────────────────────────

#include <linux/membarrier.h>
#include <sys/syscall.h>

static pthread_once_t g_membarrier_registration = PTHREAD_ONCE_INIT;

static void register_pool_membarrier() {
    syscall(__NR_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0, 0);
}

#ifdef RINNE_MEMBARRIER_COUNT
static std::atomic<std::uint64_t> g_membarrier_calls{0};
__attribute__((destructor))
static void dump_membarrier_count() {
    fprintf(stderr, "[Membarrier] total pool_membarrier() calls = %lu\n",
            (unsigned long)g_membarrier_calls.load());
}
#endif

static void pool_membarrier() {
#ifdef RINNE_MEMBARRIER_COUNT
    g_membarrier_calls.fetch_add(1, std::memory_order_relaxed);
#endif
    pthread_once(&g_membarrier_registration, register_pool_membarrier);
    syscall(__NR_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0);
}

// class_info_[ci] = [63] active (frontier > base) | [62:0] donor base, read by
// pinners (needs_xchg) to choose a plain or XCHG pin store. Its base only rises:
// publishDonorTerritory raises it before the slab_base_index CAS, so an epoch
// bump that read an older slab_base_index must not lower it again.
void PoolAllocator::raiseClassInfoBase(std::uint32_t ci, std::uint64_t base) {
    std::uint64_t cur = class_info_[ci].load(std::memory_order_relaxed);
    for (;;) {
        const std::uint64_t new_base = std::max<std::uint64_t>(cur & 0x7FFFFFFFFFFFFFFFULL, base);
        const std::uint64_t frontier =
            sc_[ci].next_slot.load(std::memory_order_relaxed) >> kSlabShift;
        const std::uint64_t next = ((frontier > new_base) ? (1ULL << 63) : 0) | new_base;
        if (next == cur) return;
        if (class_info_[ci].compare_exchange_weak(cur, next, std::memory_order_release,
                                                  std::memory_order_relaxed))
            return;
    }
}

// Call before the slab_base_index CAS that makes next_base the donor slab.
// rinne_pin_cold stores its pin BEFORE reading class_info. A pinner that still
// reads the old territory executed that read before this membarrier's fence on
// its CPU, so its earlier pin store was drained before the membarrier returned,
// i.e. before any relocator can take next_base from slab_base_index and check
// the pin. A pinner that reads the new territory pins with XCHG (full fence).
void PoolAllocator::publishDonorTerritory(SizeClass& sc, std::uint64_t next_base) {
    raiseClassInfoBase(static_cast<std::uint32_t>(&sc - sc_.data()), next_base);
    pool_membarrier();
}

void PoolAllocator::bump_compaction_epoch() {
    for (uint32_t ci = 1; ci < kNumSizeClasses; ci++)
        raiseClassInfoBase(ci, sc_[ci].slab_base_index.load(std::memory_order_relaxed));
    compaction_epoch_.fetch_add(1, std::memory_order_release);
    pool_membarrier();
}

// ─── is_handle_pinned (biased + atomic) ─────────────────────────────
// Checks both the atomic refcount AND the biased local pin count.
// Callers hold the handle's LOCK_BIT. Dekker vs the biased plain-store
// pin: pinners of donor-territory slabs use XCHG (needs_xchg) — sound
// against these plain loads. A plain pinner stores its pin BEFORE reading
// the territory (rinne_pin_cold), and a slab becomes donor territory only
// after publishDonorTerritory's membarrier: if that pinner read the old
// territory, its pin store was drained before this slab could be chosen,
// so this check sees it. (Until 2026-11-04 the territory read came first,
// leaving a stale-snapshot store-buffer window, ~1e-12 per check.)
// Global closers per check are ruinous here (membarrier IPIs: -32% load
// @20M; 2us pause-spin: -63%) because donor scans call this per candidate;
// the closer now runs once per base advance instead.
// RINNE_PINCHECK_MEMBARRIER still adds the per-check closer for paranoia runs.
static bool is_handle_pinned(HandleTable& ht, std::uint64_t handle_id) {
    HandleEntry* arena = ht.get_arena();
#ifdef RINNE_PINCHECK_MEMBARRIER
    pool_membarrier();
#endif
    uint64_t lp = arena[handle_id].local_pins.load(std::memory_order_acquire);
    if ((lp & 0xFFFFFFFFULL) != 0) return true;
    if (ht.rc_read(handle_id) != 0) return true;
    return false;
}

// ─── MegaslabPool ───────────────────────────────────────────────────

std::uint8_t* MegaslabPool::claim(std::size_t nbytes) {
    for (;;) {
        int idx = current_idx.load(std::memory_order_acquire);
        if (idx >= kNumMegaslabs) throw std::bad_alloc();

        std::size_t off = cursors[idx].fetch_add(nbytes, std::memory_order_relaxed);
        if (off + nbytes <= kMegaslabSize) {
            return bases[idx] + off;
        }

        // Overflow — advance to next megaslab. Loser retries.
        int expected = idx;
        current_idx.compare_exchange_strong(expected, idx + 1,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }
}

// ─── Constructor / Destructor ───────────────────────────────────────

PoolAllocator::PoolAllocator(std::size_t, std::size_t) {
    long ps = ::sysconf(_SC_PAGESIZE);
    page_size_ = (ps > 0) ? static_cast<std::size_t>(ps) : 4096;

    // Pre-mmap all megaslabs.
    for (int i = 0; i < MegaslabPool::kNumMegaslabs; ++i) {
        void* p = ::mmap(nullptr, MegaslabPool::kMegaslabSize,
                         PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) throw std::bad_alloc();
        NameAnonymousVma(p, MegaslabPool::kMegaslabSize,
                         "rinne-megaslab");
        megapool_.bases[i] = static_cast<std::uint8_t*>(p);
    }

    initSlabPolicy();
    initLargeTiers();
}

PoolAllocator::~PoolAllocator() {
    // Munmap meta arenas.
    for (std::size_t c = 0; c < kNumSizeClasses; ++c) {
        if (sc_[c].meta) {
            ::munmap(sc_[c].meta, kMetaArenaBytes);
            sc_[c].meta = nullptr;
        }
    }
    // Munmap megaslabs.
    for (int i = 0; i < MegaslabPool::kNumMegaslabs; ++i) {
        if (megapool_.bases[i]) {
            ::munmap(megapool_.bases[i], MegaslabPool::kMegaslabSize);
            megapool_.bases[i] = nullptr;
        }
    }
    // Munmap large tier stacks and any cached regions.
    for (int t = 0; t < kLargeTiers; ++t) {
        LargeTierState& ts = large_tiers_[t];
        std::uint32_t rp = kMinLargeReservationPages << t;
        std::size_t region_bytes = std::size_t(rp) * kLargePageBytes;
        for (std::uint32_t i = 0; i < ts.count; ++i)
            ::munmap(ts.stack[i], region_bytes);
        if (ts.stack)
            ::munmap(ts.stack, std::size_t(ts.capacity) * sizeof(void*));
    }
}

// ─── Slab policy ────────────────────────────────────────────────────

void PoolAllocator::initSlabPolicy() {
    for (std::size_t c = 0; c < kNumSizeClasses; ++c) {
        SizeClass& s = sc_[c];
        const std::size_t B = PoolHandleWord::block_size_for_class(static_cast<std::uint32_t>(c));
        s.block_size = B;
        if (B == 0) continue;

        s.blocks_per_slab = kSlabBlocks;
        s.slab_bytes = static_cast<std::size_t>(kSlabBlocks) * B;
        s.rev_bytes_per_slab =
            static_cast<std::size_t>(kSlabBlocks) * sizeof(ReverseHandle);
        s.mmap_bytes_per_slab = kBitmapBytesPerSlab + s.rev_bytes_per_slab + s.slab_bytes;

        // Eagerly mmap meta arena (MAP_NORESERVE — pages fault on demand).
        s.meta = static_cast<SlabMeta*>(
            ::mmap(nullptr, kMetaArenaBytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
        if (s.meta == MAP_FAILED) {
            s.meta = nullptr;
            throw std::bad_alloc();
        }
        NameAnonymousVma(s.meta, kMetaArenaBytes, "rinne-slab-meta");
    }
}

// ─── Slab commitment ────────────────────────────────────────────────
//
// Claim a range from the megaslab pool. No mmap, no locks.
// The atomic cursor in MegaslabPool serializes claims.

static constexpr std::uintptr_t kSlabInstalling = 1;

void PoolAllocator::ensureSlabCommitted(SizeClass& sc, std::uint64_t slab_idx) {
    if (reinterpret_cast<std::uintptr_t>(slab_data(sc, slab_idx)) > kSlabInstalling)
        return;

    std::uint8_t* expected = nullptr;
    if (__atomic_compare_exchange_n(&sc.meta[slab_idx].data, &expected,
            reinterpret_cast<std::uint8_t*>(kSlabInstalling),
            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        // Prefer recycled slab VA over fresh (bump-only, never-returned)
        // megapool arena. A recycled region was MADV_DONTNEED'd at decommit,
        // so its pages fault back zero-filled exactly like a fresh claim.
        // Ghost slabs get a reclaim chance ONLY when this class's freelist
        // is dry — an unconditional drain here puts a membarrier round on
        // the hot allocation path whenever blocked ghosts are parked. Both
        // the emptiness test and pop must hold va_free_lock: the old unlocked
        // peek raced a concurrent ghost drainer's push.
        const auto pop_recycled = [&]() -> std::uint8_t* {
            std::uint8_t expected = 0;
            while (!sc.va_free_lock.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
                expected = 0;
                rinne_spin_pause();
            }
            std::uint8_t* result = nullptr;
            if (sc.va_free_head != nullptr) {
                result = sc.va_free_head;
                sc.va_free_head = *reinterpret_cast<std::uint8_t**>(result);
                sc.va_free_count.fetch_sub(1, std::memory_order_relaxed);
            }
            sc.va_free_lock.store(0, std::memory_order_release);
            return result;
        };
        std::uint8_t* base = pop_recycled();
        if (base == nullptr &&
            ghost_head_.load(std::memory_order_relaxed) != nullptr) {
            drainGhostSlabs();
            base = pop_recycled();
        }
        if (base != nullptr) {
            // Clear the intrusive link so the slab starts zeroed like fresh VA.
            *reinterpret_cast<std::uint8_t**>(base) = nullptr;
        } else {
            std::size_t claim_bytes = (sc.mmap_bytes_per_slab + page_size_ - 1) & ~(page_size_ - 1);
            base = megapool_.claim(claim_bytes);
        }
        std::uint8_t* data_ptr = base + kBitmapBytesPerSlab + sc.rev_bytes_per_slab;
        __atomic_store_n(&sc.meta[slab_idx].data, data_ptr, __ATOMIC_RELEASE);
        bump_compaction_epoch();
        return;
    }

    // Lost the CAS -- spin until the winner publishes the real pointer.
    while (reinterpret_cast<std::uintptr_t>(
               __atomic_load_n(&sc.meta[slab_idx].data, __ATOMIC_ACQUIRE))
           == kSlabInstalling) {
        rinne_spin_pause();
    }
}

// ─── Resolve ────────────────────────────────────────────────────────

std::uint8_t* PoolAllocator::resolveHandle(std::uint64_t packed) const {
    if (!PoolHandleWord::valid(packed)) return nullptr;
    std::uint32_t ci = PoolHandleWord::size_class(packed);
    std::uint64_t si = PoolHandleWord::slab_index(packed);
    std::uint32_t st = PoolHandleWord::stripe_offset(packed);
    const SizeClass& sc = sc_[ci];
    if (!sc.meta) return nullptr;
    std::uint8_t* d = __atomic_load_n(&sc.meta[si].data, __ATOMIC_ACQUIRE);
    if (!d) return nullptr;
    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        LargeDescriptor desc;
        std::memcpy(&desc, d + std::size_t(st) * sizeof(LargeDescriptor),
                    sizeof(LargeDescriptor));
        return static_cast<std::uint8_t*>(desc.ptr);
    }
    return d + static_cast<std::size_t>(st) * sc.block_size;
}

// ─── initLargeTiers ─────────────────────────────────────────────────

void PoolAllocator::initLargeTiers() {
    for (int t = 0; t < kLargeTiers; ++t) {
        std::size_t tier_region_bytes =
            std::size_t(kMinLargeReservationPages) << t;
        tier_region_bytes *= kLargePageBytes;
        std::uint32_t cap = static_cast<std::uint32_t>(
            kLargeFreeLimit / tier_region_bytes);
        if (cap == 0) cap = 1;

        std::size_t stack_bytes = std::size_t(cap) * sizeof(void*);
        void* s = ::mmap(nullptr, stack_bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (s == MAP_FAILED) throw std::bad_alloc();
        NameAnonymousVma(s, stack_bytes, "rinne-large-stack");

        large_tiers_[t].stack    = static_cast<void**>(s);
        large_tiers_[t].capacity = cap;
        large_tiers_[t].count    = 0;
    }
}

// ─── obtainLargeRegion ──────────────────────────────────────────────

void* PoolAllocator::obtainLargeRegion(int tier, std::uint32_t reserved_pages) {
    LargeTierState& t = large_tiers_[tier];

    // ── Stack pop ──
    while (t.lock.exchange(1, std::memory_order_acquire) != 0) {
        while (t.lock.load(std::memory_order_relaxed) != 0)
            rinne_spin_pause();
    }
    if (t.count > 0) {
        void* region = t.stack[--t.count];
        ++t.live_count;
        t.lock.store(0, std::memory_order_release);
        large_diag_.cache_hits.fetch_add(1, std::memory_order_relaxed);
        return region;
    }
    t.lock.store(0, std::memory_order_release);
    large_diag_.cache_misses.fetch_add(1, std::memory_order_relaxed);

    // ── Stack miss: mmap outside the lock ──
    const std::size_t bytes = std::size_t(reserved_pages) * kLargePageBytes;
    DIAG_TIMER_START();
    void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    DIAG_TIMER_ADD(large_diag_.mmap_ns);
    if (p == MAP_FAILED) return nullptr;
    NameAnonymousVma(p, bytes, "rinne-large-region");

    while (t.lock.exchange(1, std::memory_order_acquire) != 0) {
        while (t.lock.load(std::memory_order_relaxed) != 0)
            rinne_spin_pause();
    }
    ++t.live_count;
    t.lock.store(0, std::memory_order_release);
    return p;
}

// ─── releaseLargeRegion ─────────────────────────────────────────────

void PoolAllocator::releaseLargeRegion(void* ptr, int tier,
                                        std::uint32_t reserved_pages) {
    const std::size_t bytes = std::size_t(reserved_pages) * kLargePageBytes;

    LargeTierState& t = large_tiers_[tier];

    while (t.lock.exchange(1, std::memory_order_acquire) != 0) {
        while (t.lock.load(std::memory_order_relaxed) != 0)
            rinne_spin_pause();
    }
    --t.live_count;
    t.lock.store(0, std::memory_order_release);

    rinne_decommit(ptr, bytes, &t);
}

// Callback from the decommit queue drainer — runs after madvise completes.
void DecommitQueue::reclaim_to_tier(void* ptr, LargeTierState* ts) {
    while (ts->lock.exchange(1, std::memory_order_acquire) != 0) {
        while (ts->lock.load(std::memory_order_relaxed) != 0)
            rinne_spin_pause();
    }

    ts->stack[ts->count++] = ptr;
    ts->high_water_count = std::max(ts->high_water_count, ts->count);
    ts->lock.store(0, std::memory_order_release);
}

// Callback from the decommit queue drainer — validated madvise for
// large-alloc shrinks. Sets RESIZE_BIT to block concurrent reallocs,
// verifies the descriptor still matches, then fires madvise.
void DecommitQueue::validated_decommit(Entry& e) {
    auto* pool = e.resize_pool;
    if (!pool->handle_table_.try_set_resize_bit(e.resize_handle)) return;

    std::uint64_t packed = pool->handle_table_.read_resize_locked(e.resize_handle);
    if (PoolHandleWord::size_class(packed) != PoolHandleWord::kLargeDescriptorClass) {
        pool->handle_table_.clear_resize_bit(e.resize_handle);
        return;
    }

    auto& dsc = pool->sc_[PoolHandleWord::kLargeDescriptorClass];
    std::uint64_t dslab = PoolHandleWord::slab_index(packed);
    std::uint32_t dstripe = PoolHandleWord::stripe_offset(packed);

    std::uint8_t* ddata = __atomic_load_n(&dsc.meta[dslab].data, __ATOMIC_ACQUIRE);
    if (!ddata) {
        pool->handle_table_.clear_resize_bit(e.resize_handle);
        return;
    }

    LargeDescriptor desc;
    std::memcpy(&desc, ddata + std::size_t(dstripe) * sizeof(LargeDescriptor),
                sizeof(LargeDescriptor));

    if (desc.ptr == e.expected_region && desc.used_pages <= e.threshold_pages) {
        DIAG_TIMER_START();
        ::madvise(e.addr, e.len, MADV_DONTNEED);
        DIAG_TIMER_ADD(pool->large_diag_.madvise_ns);
#ifdef POOL_DIAG
        pool->large_diag_.validated_decommit_fired.fetch_add(1, std::memory_order_relaxed);
#endif
    } else {
#ifdef POOL_DIAG
        pool->large_diag_.validated_decommit_skipped.fetch_add(1, std::memory_order_relaxed);
#endif
    }

    pool->handle_table_.clear_resize_bit(e.resize_handle);
}

// ─── Allocate ───────────────────────────────────────────────────────

PoolAllocator::Handle PoolAllocator::Allocate(std::size_t bytes) {
    const std::uint32_t ci = PoolHandleWord::smallest_class_at_least(bytes);

    if (ci == 0) {
        if (bytes == 0 || bytes > kMaxLargeAllocBytes) return 0;

        const std::uint32_t used_pages = pagesForBytes(bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        std::uint64_t dpacked = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);
        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return 0;

        Handle dh = handle_table_.insert(dpacked,
                                          static_cast<std::uint8_t*>(region));

        std::uint8_t* dslab_data = slab_data(dsc, dslab);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        __atomic_store_n(&slab_rev(dsc, dslab_data)[dstripe],
                         static_cast<ReverseHandle>(dh), __ATOMIC_RELEASE);
        return dh;
    }

    SizeClass& sc = sc_[ci];
    if (sc.blocks_per_slab == 0) return 0;

    std::uint64_t slot = sc.next_slot.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t slab = slot >> kSlabShift;
    std::uint32_t stripe = static_cast<std::uint32_t>(slot & kSlabMask);
    ensureSlabCommitted(sc, slab);

    std::uint64_t packed = PoolHandleWord::pack(ci, slab, stripe);
    std::uint8_t* slab_base = slab_data(sc, slab);
    std::uint8_t* addr = slab_base
                       + static_cast<std::size_t>(stripe) * sc.block_size;
    Handle h = handle_table_.insert(packed, addr);

    __atomic_store_n(&slab_rev(sc, slab_base)[stripe],
                     static_cast<ReverseHandle>(h), __ATOMIC_RELEASE);
    return h;
}

PoolAllocator::Handle PoolAllocator::AllocateInit(std::size_t bytes,
                                                   const void* src, std::size_t copy_len) {
    const std::uint32_t ci = PoolHandleWord::smallest_class_at_least(bytes);

    if (ci == 0) {
        if (bytes == 0 || bytes > kMaxLargeAllocBytes) return 0;

        const std::uint32_t used_pages = pagesForBytes(bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        std::uint64_t dpacked = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);
        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return 0;

        Handle dh = handle_table_.insert(dpacked,
                                          static_cast<std::uint8_t*>(region));
        std::memcpy(region, src, copy_len);

        std::uint8_t* dslab_data = slab_data(dsc, dslab);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        __atomic_store_n(&slab_rev(dsc, dslab_data)[dstripe],
                         static_cast<ReverseHandle>(dh), __ATOMIC_RELEASE);
        return dh;
    }

    SizeClass& sc = sc_[ci];
    if (sc.blocks_per_slab == 0) return 0;

    std::uint64_t slot = sc.next_slot.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t slab = slot >> kSlabShift;
    std::uint32_t stripe = static_cast<std::uint32_t>(slot & kSlabMask);
    ensureSlabCommitted(sc, slab);

    std::uint64_t packed = PoolHandleWord::pack(ci, slab, stripe);
    std::uint8_t* slab_base = slab_data(sc, slab);
    std::uint8_t* addr = slab_base
                       + static_cast<std::size_t>(stripe) * sc.block_size;
    Handle h = handle_table_.insert(packed, addr);
    std::memcpy(addr, src, copy_len);

    __atomic_store_n(&slab_rev(sc, slab_base)[stripe],
                     static_cast<ReverseHandle>(h), __ATOMIC_RELEASE);
    return h;
}

// DO NOT PUBLISH THE DESTINATION BEFORE IT IS FILLED.
//
// new_dst is a raw address, and in a compacting allocator a raw address is only valid while
// the block cannot move. Publishing new_h into slab_rev makes it reachable by the donor scan
// further down, which relocates any block it finds that is unpinned and unlocked -- and a
// block freshly minted by insert() is both. The nt_copy then lands in the stripe the block
// just vacated, and the handle points at whatever the donor memcpy carried over, i.e. the
// pre-copy contents.
//
// MEASURED, not theorised (RINNE_REALLOC_AUDIT=1, 2026-08-02):
//   REALLOC DEST RELOCATED DURING COPY: h=991778 new_h=991779 n=16 ci=1
//     dp_pre  = class 2 slab 284 stripe 1020
//     dp_post = class 2 slab 285 stripe 0
//     srcBefore==srcAfter (source stable), dst==srcAfter (our copy landed correctly)
// The copy was byte-correct into an address that was no longer ours. Axiom saw the TRLMap
// chunk lose its entry bytes: contBefore=29 -> contAfter=0 when the relocation completed
// before the copy, and 927 -> 397 when it landed mid-copy.
//
// THE FIX is to defer the slab_rev store until after nt_copy. The donor scan finds candidates
// ONLY through rev[stripe] and skips on candidate == 0, so an unpublished block is simply
// invisible for the duration of the fill. The stripe comes from the monotonic next_slot
// frontier and has never been handed out before, so its rev slot is still the zero page.
//
// Holding the handle lock across the fill (insert_locked/unlock_handle) would also work and
// is more general, but it is NOT safe here: lookup_and_remove() below SPINS on LOCK_BIT, so
// locking new_h first would create a hold-and-wait edge that does not exist today. Deferring
// the publish adds no lock ordering at all.
//
// EVERY return path between the allocation and the copy must still publish, or the block
// stays permanently unreachable to compaction and its slab can never be evacuated.
PoolAllocator::Handle PoolAllocator::Reallocate(Handle h, std::size_t new_bytes) {
    if (__builtin_expect(!h, 0)) return 0;

    const std::uint32_t new_ci = PoolHandleWord::smallest_class_at_least(new_bytes);
    const bool new_is_large = (new_ci == 0);

    if (__builtin_expect(new_is_large && (new_bytes == 0 || new_bytes > kMaxLargeAllocBytes), 0))
        return 0;

    // ── Step 1: Alloc new (locked) ───────────────────────────────

    // Prefetch h's HT cell — alloc work below gives DRAM time to respond.
    handle_table_.prefetch_for_key(h);

    Handle new_h;
    std::uint64_t new_packed;
    std::uint8_t* new_dst;
    std::size_t copy_bytes;
    ReverseHandle* new_rev_slot;   // see the header comment: published only after the fill

    if (new_is_large) {
        const std::uint32_t used_pages = pagesForBytes(new_bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        new_packed = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);

        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return 0;

        new_h = handle_table_.insert(new_packed,
                                             static_cast<std::uint8_t*>(region));

        std::uint8_t* dslab_data = __atomic_load_n(&dsc.meta[dslab].data, __ATOMIC_ACQUIRE);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        new_rev_slot = &slab_rev(dsc, dslab)[dstripe];   // published after the fill

        new_dst = static_cast<std::uint8_t*>(region);
        copy_bytes = std::size_t(used_pages) * kLargePageBytes;
    } else {
        SizeClass& new_sc = sc_[new_ci];
        if (__builtin_expect(new_sc.blocks_per_slab == 0, 0)) return 0;

        std::uint64_t new_slot = new_sc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t new_slab = new_slot >> kSlabShift;
        std::uint32_t new_stripe = static_cast<std::uint32_t>(new_slot & kSlabMask);
        ensureSlabCommitted(new_sc, new_slab);

        new_packed = PoolHandleWord::pack(new_ci, new_slab, new_stripe);
        new_dst = slab_data(new_sc, new_slab)
                + static_cast<std::size_t>(new_stripe) * new_sc.block_size;
        new_h = handle_table_.insert(new_packed, new_dst);
        new_rev_slot = &slab_rev(new_sc, new_slab)[new_stripe];  // published after the fill
        copy_bytes = new_sc.block_size;
    }

    // ── Step 2: Lock old h, copy data, inline dealloc ────────────
    const std::uint64_t h_hash = HandleTable::hash_key(h);

    // AUDIT (RINNE_REALLOC_AUDIT=1). Which of the four ways can Reallocate hand back a
    // block that does not carry the old bytes?
    //   NO-COPY EXIT      -- lookup_and_remove missed, or the packed word was invalid, so
    //                        the function returns a fresh uninitialised block and never
    //                        copies at all. Caller sees every byte zero.
    //   DEST RELOCATED    -- new_h is published into the handle table AND the rev map
    //                        before nt_copy fills it, and it is not pinned, so a
    //                        concurrent donor-pull can move it out from under the copy.
    //                        Before-copy detection = total loss; after-copy = partial.
    //   SOURCE MUTATED    -- the old block moved or was reused while we read it.
    //   COPY DID NOT LAND -- nt_copy's non-temporal stores are not visible.
    static const bool rr_audit = [] {
        const char* e = std::getenv("RINNE_REALLOC_AUDIT"); return e && e[0] == '1';
    }();

    {
    std::uint64_t packed = 0;
    if (!handle_table_.lookup_and_remove(h, &packed, h_hash)) {
        if (rr_audit) {
            std::fprintf(stderr, "[rinne] REALLOC NO-COPY EXIT: lookup_and_remove missed "
                         "h=%llu new_bytes=%zu\n", (unsigned long long)h, new_bytes);
            std::fflush(stderr);
            std::abort();
        }
        // No copy happens on this path, so the block is final as-is: publish it now or it
        // is never reachable by compaction.
        __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                         __ATOMIC_RELEASE);
        return new_h;
    }
    if (!PoolHandleWord::valid(packed)) {
        if (rr_audit) {
            std::fprintf(stderr, "[rinne] REALLOC NO-COPY EXIT: packed invalid h=%llu "
                         "packed=%llu new_bytes=%zu\n", (unsigned long long)h,
                         (unsigned long long)packed, new_bytes);
            std::fflush(stderr);
            std::abort();
        }
        __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                         __ATOMIC_RELEASE);
        handle_table_.recycle_index(h);
        return new_h;
    }

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    SizeClass& sc = sc_[ci];

    std::uint64_t freed_slab = PoolHandleWord::slab_index(packed);
    std::uint32_t freed_stripe = PoolHandleWord::stripe_offset(packed);

    // ── Capture large descriptor before slab work can overwrite it ──
    void* old_large_ptr = nullptr;
    std::uint32_t old_large_reserved = 0;
    int old_large_tier = -1;

    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        std::uint8_t* ddata = __atomic_load_n(&sc.meta[freed_slab].data, __ATOMIC_ACQUIRE);
        if (ddata) {
            LargeDescriptor desc;
            std::memcpy(&desc, ddata + std::size_t(freed_stripe) * sc.block_size,
                        sizeof(LargeDescriptor));
            old_large_ptr = desc.ptr;
            old_large_reserved = desc.reserved_pages;
            old_large_tier = tierForReservedPages(old_large_reserved);
        }
    }

    std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);

    // nt_copy old → new.
    {
        std::uint8_t* old_src;
        std::size_t old_usable;
        if (old_large_ptr) {
            old_src = static_cast<std::uint8_t*>(old_large_ptr);
            old_usable = std::size_t(old_large_reserved) * kLargePageBytes;
        } else {
            old_src = slab_data(sc, freed_slab)
                    + static_cast<std::size_t>(freed_stripe) * sc.block_size;
            old_usable = sc.block_size;
        }
        const std::size_t n_copy = std::min(old_usable, copy_bytes);
        if (rr_audit) {
            // Strided sampling, not a full-block checksum: the full version dropped write
            // throughput 1.4M -> 566k w/s and the defect stopped reproducing, i.e. the
            // instrument was slow enough to close the race it was built to catch.
            const std::size_t step = n_copy > 64 ? (n_copy / 64) : 1;
            std::uint64_t dp = 0;
            const bool dest_ok_pre = handle_table_.lookup(new_h, &dp) && dp == new_packed;
            std::uint64_t sb = 0;
            for (std::size_t i = 0; i < n_copy; i += step) sb = sb * 1315423911u + old_src[i];

            nt_copy(new_dst, old_src, n_copy);

            std::uint64_t dp2 = 0;
            const bool dest_ok_post = handle_table_.lookup(new_h, &dp2) && dp2 == new_packed;
            std::uint64_t sa = 0, da = 0;
            for (std::size_t i = 0; i < n_copy; i += step) sa = sa * 1315423911u + old_src[i];
            for (std::size_t i = 0; i < n_copy; i += step) da = da * 1315423911u + new_dst[i];

            const char* verdict = nullptr;
            if (!dest_ok_pre)       verdict = "DEST RELOCATED BEFORE COPY";
            else if (!dest_ok_post) verdict = "DEST RELOCATED DURING COPY";
            else if (sb != sa)      verdict = "SOURCE MUTATED DURING COPY";
            else if (da != sa)      verdict = "COPY DID NOT LAND";
            if (verdict) {
                std::fprintf(stderr,
                    "[rinne] REALLOC %s: h=%llu new_h=%llu n=%zu ci=%u new_packed=%llu "
                    "dp_pre=%llu dp_post=%llu srcBefore=%llu srcAfter=%llu dst=%llu\n",
                    verdict, (unsigned long long)h, (unsigned long long)new_h, n_copy, ci,
                    (unsigned long long)new_packed, (unsigned long long)dp,
                    (unsigned long long)dp2, (unsigned long long)sb,
                    (unsigned long long)sa, (unsigned long long)da);
                std::fflush(stderr);
                std::abort();
            }
        } else {
            nt_copy(new_dst, old_src, n_copy);
        }
    }

    // THE BLOCK IS NOW FILLED -- only now is it safe for the donor scan to see it and move
    // it. Every return below this point is covered by this single store.
    __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                     __ATOMIC_RELEASE);

    // ── slab-0 free ──────────────────────────────────────────────
    if (freed_slab == base) {
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        return new_h;
    }

    // ── cross-slab — scan bitmap for donor, pull ─────────────────
    {
        int tid = -1;
        unsigned transient_retries = 0;

#ifdef RINNE_NO_DONOR
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        (void)tid;
        return new_h;
#endif

    realloc_acquire_base:
        base = sc.slab_base_index.load(std::memory_order_acquire);
        if (freed_slab <= base) {
            if (freed_slab == base)
                gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
            handle_table_.recycle_index(h);
            if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
            return new_h;
        }

        std::uint8_t* base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_ACQUIRE);
        if (__builtin_expect(!base_data, 0)) { rinne_spin_pause(); goto realloc_acquire_base; }

        tid = acquireScanSlot();

        base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_SEQ_CST);
        if (__builtin_expect(!base_data, 0)) {
            releaseScanSlot(tid);
            rinne_spin_pause();
            goto realloc_acquire_base;
        }

        std::uint64_t* bm = reinterpret_cast<std::uint64_t*>(base_data - sc.rev_bytes_per_slab - kBitmapBytesPerSlab);
        ReverseHandle* rev =
            reinterpret_cast<ReverseHandle*>(base_data - sc.rev_bytes_per_slab);

        Handle H_move = 0;
        std::uint32_t donor_stripe = 0;
        bool had_transient_skip = false;
        bool had_pin_skip = false;

        {
        std::uint32_t cursor_pos = sc.scan_cursor.load(std::memory_order_relaxed);
        std::uint32_t start_word = cursor_pos / 64;

        for (std::uint32_t i = 0; i < kBitmapWordsPerSlab; ++i) {
            std::uint32_t wi = (start_word + i) % kBitmapWordsPerSlab;
            std::uint64_t word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
            std::uint64_t live_bits = ~word;

            while (live_bits != 0) {
                std::uint32_t bit_idx = __builtin_ctzll(live_bits);
                std::uint32_t stripe = wi * 64 + bit_idx;
                std::uint64_t lock_bit = 1ULL << (stripe % 64);
                std::uint32_t lock_wi = stripe / 64;

                std::uint64_t prev_lock = sc.donor_locks[lock_wi].fetch_or(
                    lock_bit, std::memory_order_acquire);
                if (__builtin_expect(prev_lock & lock_bit, 0)) {
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
                if (word & (1ULL << bit_idx)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t candidate = __atomic_load_n(&rev[stripe], __ATOMIC_ACQUIRE);
                if (candidate == 0) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                if (!handle_table_.try_lock(candidate)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t donor_packed = handle_table_.read_locked(candidate);
                if (is_handle_pinned(handle_table_,candidate)) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_pin_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }
                if (PoolHandleWord::size_class(donor_packed) != ci ||
                    PoolHandleWord::slab_index(donor_packed) != base ||
                    PoolHandleWord::stripe_offset(donor_packed) != stripe) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                H_move = candidate;
                donor_stripe = stripe;
                goto realloc_found_donor;
            }
        }
        }

        // Scan exhausted.
        releaseScanSlot(tid);
        if (had_transient_skip && !had_pin_skip) {
            // Transient skips are other threads' momentary donor/handle locks.
            // Retrying forever assumes one of them always wins; with many
            // concurrent movers over a nearly drained base slab none did
            // (2026-09-16 5B load: 12 route/partition workers at 100% CPU here
            // for minutes, no progress, foreground stopped). Bounded retry,
            // then leave the hole: the gap path below is the same legitimate
            // outcome as "nothing to pull" and a later mover fills it.
            if (++transient_retries < kDonorTransientRetryLimit) {
                donorRetryBackoff(transient_retries);
                goto realloc_acquire_base;
            }
        }
        // Pinned donors — ghost the slab, retry with new base
        if (had_pin_skip) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base == base) {
                publishDonorTerritory(sc, base + 1);
                if (sc.slab_base_index.compare_exchange_strong(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw)
                        sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
                }
            }
            goto realloc_acquire_base;
        }
        // No pins, no transient — just gap and return
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        return new_h;

    realloc_found_donor:
        // Ghost slab protocol: same as Deallocate path.

        std::uint8_t* src = base_data + static_cast<std::size_t>(donor_stripe) * sc.block_size;
        std::uint8_t* dst = slab_data(sc, freed_slab)
                          + static_cast<std::size_t>(freed_stripe) * sc.block_size;
        nt_copy(dst, src, sc.block_size);

        {
            std::uint8_t* addr = dst;
            if (ci == PoolHandleWord::kLargeDescriptorClass) {
                LargeDescriptor desc;
                std::memcpy(&desc, dst, sizeof(LargeDescriptor));
                addr = static_cast<std::uint8_t*>(desc.ptr);
            }
            handle_table_.update_and_unlock(H_move, packed, addr);
        }

        __atomic_store_n(&slab_rev(sc, freed_slab)[freed_stripe],
                         static_cast<ReverseHandle>(H_move), __ATOMIC_RELEASE);

        std::uint32_t d_word_idx = donor_stripe / 64;
        std::uint64_t d_bit = 1ULL << (donor_stripe % 64);
        __atomic_fetch_or(&bm[d_word_idx], d_bit, __ATOMIC_RELEASE);
        sc.donor_locks[d_word_idx].fetch_and(~d_bit, std::memory_order_release);

        releaseScanSlot(tid);

        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);

        std::uint32_t prev = sc.meta[base].freed_count.fetch_add(
            1, std::memory_order_acq_rel);
        if (__builtin_expect(prev + 1 == sc.blocks_per_slab, 0)) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base <= base) publishDonorTerritory(sc, base + 1);
            while (old_base <= base) {
                if (sc.slab_base_index.compare_exchange_weak(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw) sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
    
                }
            }
            decommitSlab(sc, base);
        } else if (!maybeCloseFrontierTail(sc, base, prev + 1)) {
            advanceScanCursor(sc, base);
        }
    }
    }

    return new_h;
}

// ─── AllocatePacked ─────────────────────────────────────────────────
//
// Regular path: claim a slot in the smallest fitting size class.
// Large path (bytes > kMaxPooledBlockBytes): obtain a backing region
// from the tier system, claim a class-255 descriptor slot, install
// the LargeDescriptor, return a handle that points to the descriptor.

PoolAllocator::Allocation PoolAllocator::AllocatePacked(std::size_t bytes) {
    const std::uint32_t ci = PoolHandleWord::smallest_class_at_least(bytes);

    if (ci == 0) {
        if (bytes == 0 || bytes > kMaxLargeAllocBytes) return {0, 0};

        const std::uint32_t used_pages = pagesForBytes(bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        std::uint64_t dpacked = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);
        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return {0, 0};

        Handle dh = handle_table_.insert(dpacked,
                                                 static_cast<std::uint8_t*>(region));

        std::uint8_t* dslab_data = slab_data(dsc, dslab);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        __atomic_store_n(&slab_rev(dsc, dslab_data)[dstripe],
                         static_cast<ReverseHandle>(dh), __ATOMIC_RELEASE);
        return {dh, dpacked};
    }

    SizeClass& sc = sc_[ci];
    if (sc.blocks_per_slab == 0) return {0, 0};

    std::uint64_t slot = sc.next_slot.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t slab = slot >> kSlabShift;
    std::uint32_t stripe = static_cast<std::uint32_t>(slot & kSlabMask);
    ensureSlabCommitted(sc, slab);

    std::uint64_t packed = PoolHandleWord::pack(ci, slab, stripe);
    std::uint8_t* slab_base = slab_data(sc, slab);
    std::uint8_t* addr = slab_base
                       + static_cast<std::size_t>(stripe) * sc.block_size;
    Handle h = handle_table_.insert(packed, addr);

    __atomic_store_n(&slab_rev(sc, slab_base)[stripe],
                     static_cast<ReverseHandle>(h), __ATOMIC_RELEASE);
    return {h, packed};
}

// ─── AllocatePackedInit ─────────────────────────────────────────────
//
// Like AllocatePacked, but copies src data into the block while the
// handle is still locked.  The memcpy completes before the rev entry
// is written, so no other thread can discover the handle during the copy.

PoolAllocator::Allocation PoolAllocator::AllocatePackedInit(
    std::size_t bytes, const void* src, std::size_t copy_len) {

    const std::uint32_t ci = PoolHandleWord::smallest_class_at_least(bytes);

    if (ci == 0) {
        if (bytes == 0 || bytes > kMaxLargeAllocBytes) return {0, 0};

        const std::uint32_t used_pages = pagesForBytes(bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        std::uint64_t dpacked = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);
        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return {0, 0};

        Handle dh = handle_table_.insert(dpacked,
                                                 static_cast<std::uint8_t*>(region));

        std::memcpy(region, src, copy_len);

        std::uint8_t* dslab_data = slab_data(dsc, dslab);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        __atomic_store_n(&slab_rev(dsc, dslab_data)[dstripe],
                         static_cast<ReverseHandle>(dh), __ATOMIC_RELEASE);
        return {dh, dpacked};
    }

    SizeClass& sc = sc_[ci];
    if (sc.blocks_per_slab == 0) return {0, 0};

    std::uint64_t slot = sc.next_slot.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t slab = slot >> kSlabShift;
    std::uint32_t stripe = static_cast<std::uint32_t>(slot & kSlabMask);
    ensureSlabCommitted(sc, slab);

    std::uint64_t packed = PoolHandleWord::pack(ci, slab, stripe);
    std::uint8_t* slab_base = slab_data(sc, slab);
    std::uint8_t* addr = slab_base
                       + static_cast<std::size_t>(stripe) * sc.block_size;
    Handle h = handle_table_.insert(packed, addr);

    std::memcpy(addr, src, copy_len);

    __atomic_store_n(&slab_rev(sc, slab_base)[stripe],
                     static_cast<ReverseHandle>(h), __ATOMIC_RELEASE);
    return {h, packed};
}

// ─── Read ───────────────────────────────────────────────────────────

PoolAllocator::ReadResult PoolAllocator::Read(
        Handle h, std::uint64_t /*cached_packed*/,
        std::size_t offset, std::size_t count, void* out) const {
    if (!h) return {false, 0};

    std::uint64_t packed = 0;
    if (__builtin_expect(!handle_table_.lookup_and_lock(h, &packed), 0)) return {false, 0};

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    std::uint8_t* addr = handle_table_.read_address(h);

    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        const SizeClass& dsc = sc_[ci];
        std::uint64_t slab = PoolHandleWord::slab_index(packed);
        std::uint32_t stripe = PoolHandleWord::stripe_offset(packed);
        std::uint8_t* ddata = __atomic_load_n(&dsc.meta[slab].data, __ATOMIC_ACQUIRE);
        if (!ddata) {
            handle_table_.unlock_handle(h, packed);
            return {false, packed};
        }
        LargeDescriptor desc;
        std::memcpy(&desc, ddata + std::size_t(stripe) * sizeof(LargeDescriptor),
                    sizeof(LargeDescriptor));
        std::size_t usable = std::size_t(desc.used_pages) * kLargePageBytes;
        if (!addr || offset + count > usable) {
            handle_table_.unlock_handle(h, packed);
            return {false, packed};
        }
        handle_table_.unlock_handle(h, packed);
#ifdef POOL_DIAG
        large_diag_.read_calls.fetch_add(1, std::memory_order_relaxed);
#endif
        DIAG_TIMER_START();
        std::memcpy(out, addr + offset, count);
        DIAG_TIMER_ADD(large_diag_.memcpy_ns);
#ifdef POOL_DIAG
        large_diag_.memcpy_bytes.fetch_add(count, std::memory_order_relaxed);
#endif
        return {true, packed};
    }

    const SizeClass& sc = sc_[ci];
    if (offset + count > sc.block_size) {
        handle_table_.unlock_handle(h, packed);
        return {false, packed};
    }
    std::memcpy(out, addr + offset, count);
    handle_table_.unlock_handle(h, packed);
    return {true, packed};
}

// ─── ReadSeqlock ────────────────────────────────────────────────────
//
// Lock-free read via rev-based validation. No arena access on fast path.
//
// Fast path: cached_packed gives (ci, slab, stripe). Check rev[stripe] == h,
// copy data (same cache lines as rev — L1/L2 hot), re-check rev. Zero DRAM.
//
// Slow path (rev mismatch): fall back to locked Read for fresh packed.

PoolAllocator::ReadResult PoolAllocator::ReadSeqlock(
        Handle h, std::uint64_t cached_packed,
        std::size_t offset, std::size_t count, void* out) const {
    if (!h) return {false, 0};

    // Derive position from cached packed.
    std::uint32_t ci = PoolHandleWord::size_class(cached_packed);
    const SizeClass& sc = sc_[ci];
    std::uint64_t slab = PoolHandleWord::slab_index(cached_packed);
    std::uint32_t stripe = PoolHandleWord::stripe_offset(cached_packed);

    // Fast path: rev validates h is still at this position.
    std::uint8_t* data = __atomic_load_n(&sc.meta[slab].data, __ATOMIC_ACQUIRE);
    if (!data || offset + count > sc.block_size)
        return Read(h, cached_packed, offset, count, out);  // slow path

    const ReverseHandle* rev = reinterpret_cast<const ReverseHandle*>(
        data - sc.rev_bytes_per_slab);

    if (__atomic_load_n(&rev[stripe], __ATOMIC_ACQUIRE) != h)
        return Read(h, cached_packed, offset, count, out);  // slow path

    // Copy from slab — same page as rev, L1/L2 hot.
    std::memcpy(out, data + static_cast<std::size_t>(stripe) * sc.block_size + offset, count);

    // Re-check: if rev still shows h, data is valid.
    if (__atomic_load_n(&rev[stripe], __ATOMIC_ACQUIRE) == h)
        return {true, cached_packed};

    // Compaction moved h during copy — discard, slow path.
    return Read(h, cached_packed, offset, count, out);
}

// ─── Write ──────────────────────────────────────────────────────────

PoolAllocator::ReadResult PoolAllocator::Write(
        Handle h, std::uint64_t /*cached_packed*/,
        std::size_t offset, std::size_t count, const void* in) {
    if (!h) return {false, 0};

    std::uint64_t packed = 0;
    if (__builtin_expect(!handle_table_.lookup_and_lock(h, &packed), 0)) return {false, 0};

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    std::uint8_t* addr = handle_table_.read_address(h);

    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        const SizeClass& dsc = sc_[ci];
        std::uint64_t slab = PoolHandleWord::slab_index(packed);
        std::uint32_t stripe = PoolHandleWord::stripe_offset(packed);
        std::uint8_t* ddata = __atomic_load_n(&dsc.meta[slab].data, __ATOMIC_ACQUIRE);
        if (!ddata) {
            handle_table_.unlock_handle(h, packed);
            return {false, packed};
        }
        LargeDescriptor desc;
        std::memcpy(&desc, ddata + std::size_t(stripe) * sizeof(LargeDescriptor),
                    sizeof(LargeDescriptor));
        std::size_t usable = std::size_t(desc.used_pages) * kLargePageBytes;
        if (!addr || offset + count > usable) {
            handle_table_.unlock_handle(h, packed);
            return {false, packed};
        }
        handle_table_.unlock_handle(h, packed);
#ifdef POOL_DIAG
        large_diag_.write_calls.fetch_add(1, std::memory_order_relaxed);
#endif
        DIAG_TIMER_START();
        std::memcpy(addr + offset, in, count);
        DIAG_TIMER_ADD(large_diag_.memcpy_ns);
#ifdef POOL_DIAG
        large_diag_.memcpy_bytes.fetch_add(count, std::memory_order_relaxed);
#endif
        return {true, packed};
    }

    const SizeClass& sc = sc_[ci];
    if (offset + count > sc.block_size) {
        handle_table_.unlock_handle(h, packed);
        return {false, packed};
    }
    std::memcpy(addr + offset, in, count);
    handle_table_.unlock_handle(h, packed);
    return {true, packed};
}

// ─── gapBaseSlabEntry (private) ──────────────────────────────────────

void PoolAllocator::gapBaseSlabEntry(SizeClass& sc, std::uint64_t slab,
                                     std::uint32_t stripe, Handle /*h*/,
                                     std::uint64_t /*h_hash*/) {
    // App-freed stripe: clear its rev entry so the ghost-slab drain gate
    // never waits on this (soon recycled) handle. Dead blocks have no
    // legal readers; only relocated-out stripes need the grace gate.
    __atomic_store_n(&slab_rev(sc, slab)[stripe], ReverseHandle{0},
                     __ATOMIC_RELEASE);

    std::uint64_t* bm = slab_bitmap(sc, slab);
    std::uint32_t word_idx = stripe / 64;
    std::uint64_t bit = 1ULL << (stripe % 64);
    __atomic_fetch_or(&bm[word_idx], bit, __ATOMIC_RELEASE);

    std::uint32_t prev = sc.meta[slab].freed_count.fetch_add(
        1, std::memory_order_acq_rel);
    if (__builtin_expect(prev + 1 == sc.blocks_per_slab, 0)) {
        // Advance base BEFORE decommit so other threads stop targeting this slab.
        std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
        if (old_base <= slab) publishDonorTerritory(sc, slab + 1);
        while (old_base <= slab) {
            if (sc.slab_base_index.compare_exchange_weak(old_base, slab + 1,
                    std::memory_order_release, std::memory_order_relaxed)) {
                sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw) sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                sc.decommit_cursor.store(0, std::memory_order_relaxed);
                bump_compaction_epoch();

            }
        }
        decommitSlab(sc, slab);
    } else if (!maybeCloseFrontierTail(sc, slab, prev + 1)) {
        advanceScanCursor(sc, slab);
    }
}

// ─── Deallocate ─────────────────────────────────────────────────────
//
// Bitmap-based. No cursor. No rev locks. Atomic rev. Packed verify.
// No mmap/munmap — decommit uses MADV_DONTNEED.

void PoolAllocator::Deallocate(Handle h) {
    if (__builtin_expect(!h, 0)) return;

    std::uint64_t packed = 0;
    if (__builtin_expect(!handle_table_.lookup_and_remove(h, &packed), 0)) return;
    if (__builtin_expect(!PoolHandleWord::valid(packed), 0)) {
        handle_table_.recycle_index(h);
        return;
    }

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    SizeClass& sc = sc_[ci];

    std::uint64_t freed_slab = PoolHandleWord::slab_index(packed);
    std::uint32_t freed_stripe = PoolHandleWord::stripe_offset(packed);

    // ── Capture large descriptor before slab work can overwrite it ──
    void* large_ptr = nullptr;
    std::uint32_t large_reserved = 0;
    int large_tier = -1;

    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        std::uint8_t* ddata = __atomic_load_n(&sc.meta[freed_slab].data, __ATOMIC_ACQUIRE);
        if (ddata) {
            LargeDescriptor desc;
            std::memcpy(&desc, ddata + std::size_t(freed_stripe) * sc.block_size,
                        sizeof(LargeDescriptor));
            large_ptr = desc.ptr;
            large_reserved = desc.reserved_pages;
            large_tier = tierForReservedPages(large_reserved);
        }
    }

    std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);

    // ── slab-0 free ──────────────────────────────────────────────
    if (freed_slab == base) {
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (large_ptr) releaseLargeRegion(large_ptr, large_tier, large_reserved);
        return;
    }

    // ── cross-slab — scan bitmap for donor, pull ─────────────────
    {
        int tid = -1;
        unsigned transient_retries = 0;

#ifdef RINNE_NO_DONOR
        // Diagnostic: no gap-fill relocation — just mark the gap.
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (large_ptr) releaseLargeRegion(large_ptr, large_tier, large_reserved);
        (void)tid;
        return;
#endif

    dealloc_acquire_base:
        base = sc.slab_base_index.load(std::memory_order_acquire);
        if (freed_slab <= base) {
            if (freed_slab == base)
                gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
            handle_table_.recycle_index(h);
            if (large_ptr) releaseLargeRegion(large_ptr, large_tier, large_reserved);
            return;
        }

        std::uint8_t* base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_ACQUIRE);
        if (__builtin_expect(!base_data, 0)) { rinne_spin_pause(); goto dealloc_acquire_base; }

        tid = acquireScanSlot();

        base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_SEQ_CST);
        if (__builtin_expect(!base_data, 0)) {
            releaseScanSlot(tid);
            rinne_spin_pause();
            goto dealloc_acquire_base;
        }

        std::uint64_t* bm = reinterpret_cast<std::uint64_t*>(base_data - sc.rev_bytes_per_slab - kBitmapBytesPerSlab);
        ReverseHandle* rev =
            reinterpret_cast<ReverseHandle*>(base_data - sc.rev_bytes_per_slab);

        Handle H_move = 0;
        std::uint32_t donor_stripe = 0;
        bool had_transient_skip = false;
        bool had_pin_skip = false;

        {
        std::uint32_t cursor_pos = sc.scan_cursor.load(std::memory_order_relaxed);
        std::uint32_t start_word = cursor_pos / 64;

        for (std::uint32_t i = 0; i < kBitmapWordsPerSlab; ++i) {
            std::uint32_t wi = (start_word + i) % kBitmapWordsPerSlab;
            std::uint64_t word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
            std::uint64_t live_bits = ~word;

            while (live_bits != 0) {
                std::uint32_t bit_idx = __builtin_ctzll(live_bits);
                std::uint32_t stripe = wi * 64 + bit_idx;
                std::uint64_t lock_bit = 1ULL << (stripe % 64);
                std::uint32_t lock_wi = stripe / 64;

                std::uint64_t prev_lock = sc.donor_locks[lock_wi].fetch_or(
                    lock_bit, std::memory_order_acquire);
                if (__builtin_expect(prev_lock & lock_bit, 0)) {
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
                if (word & (1ULL << bit_idx)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t candidate = __atomic_load_n(&rev[stripe], __ATOMIC_ACQUIRE);
                if (candidate == 0) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                if (!handle_table_.try_lock(candidate)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t donor_packed = handle_table_.read_locked(candidate);
                if (is_handle_pinned(handle_table_,candidate)) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_pin_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }
                if (PoolHandleWord::size_class(donor_packed) != ci ||
                    PoolHandleWord::slab_index(donor_packed) != base ||
                    PoolHandleWord::stripe_offset(donor_packed) != stripe) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                H_move = candidate;
                donor_stripe = stripe;
                goto found_donor;
            }
        }
        }

        // Scan exhausted.
        releaseScanSlot(tid);
        if (had_transient_skip && !had_pin_skip) {
            // All skips were transient (LOCK_BIT, donor_lock). Retry, but
            // bounded: see Reallocate for the measured livelock this closes.
            if (++transient_retries < kDonorTransientRetryLimit) {
                donorRetryBackoff(transient_retries);
                goto dealloc_acquire_base;
            }
        }
        // Only pinned objects remain in base slab. Ghost it: advance
        // slab_base_index so the donor cursor moves to the next slab.
        if (had_pin_skip) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base == base) {
                publishDonorTerritory(sc, base + 1);
                if (sc.slab_base_index.compare_exchange_strong(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw)
                        sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
                }
            }
            // Retry with the new base slab — it has unpinned donors
            goto dealloc_acquire_base;
        }
        // No pins, no transient — slab is empty. Just gap and recycle.
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (large_ptr) releaseLargeRegion(large_ptr, large_tier, large_reserved);
        goto dealloc_done;

    found_donor: {
        // Ghost slab protocol: copy data, swap address. Old location stays
        // valid in the ghost slab until epoch drains and slab is decommitted.

        std::uint8_t* src = base_data + static_cast<std::size_t>(donor_stripe) * sc.block_size;
        std::uint8_t* dst = slab_data(sc, freed_slab)
                          + static_cast<std::size_t>(freed_stripe) * sc.block_size;
        nt_copy(dst, src, sc.block_size);

        {
            std::uint8_t* addr = dst;
            if (ci == PoolHandleWord::kLargeDescriptorClass) {
                LargeDescriptor desc;
                std::memcpy(&desc, dst, sizeof(LargeDescriptor));
                addr = static_cast<std::uint8_t*>(desc.ptr);
            }
            handle_table_.update_and_unlock(H_move, packed, addr);
        }

        __atomic_store_n(&slab_rev(sc, freed_slab)[freed_stripe],
                         static_cast<ReverseHandle>(H_move), __ATOMIC_RELEASE);

        std::uint32_t d_word_idx = donor_stripe / 64;
        std::uint64_t d_bit = 1ULL << (donor_stripe % 64);
        __atomic_fetch_or(&bm[d_word_idx], d_bit, __ATOMIC_RELEASE);

        sc.donor_locks[d_word_idx].fetch_and(~d_bit, std::memory_order_release);

        releaseScanSlot(tid);

        handle_table_.recycle_index(h);
        if (large_ptr) releaseLargeRegion(large_ptr, large_tier, large_reserved);

        std::uint32_t prev = sc.meta[base].freed_count.fetch_add(
            1, std::memory_order_acq_rel);
        if (__builtin_expect(prev + 1 == sc.blocks_per_slab, 0)) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base <= base) publishDonorTerritory(sc, base + 1);
            while (old_base <= base) {
                if (sc.slab_base_index.compare_exchange_weak(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw) sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
    
                }
            }
            decommitSlab(sc, base);
        } else if (!maybeCloseFrontierTail(sc, base, prev + 1)) {
            advanceScanCursor(sc, base);
        }
    } // found_donor

    dealloc_done: ;
    }
}

// ─── DeallocatePacked ───────────────────────────────────────────────

void PoolAllocator::DeallocatePacked(Handle h, std::uint64_t /*cached_packed*/) {
    Deallocate(h);
}

// ─── ReallocatePacked ───────────────────────────────────────────────

PoolAllocator::Allocation PoolAllocator::ReallocatePacked(
        Handle h, std::uint64_t cached_packed, std::size_t new_bytes) {
    if (__builtin_expect(!h, 0)) return {0, 0};

    const std::uint32_t new_ci = PoolHandleWord::smallest_class_at_least(new_bytes);
    const bool new_is_large = (new_ci == 0);

    if (__builtin_expect(new_is_large && (new_bytes == 0 || new_bytes > kMaxLargeAllocBytes), 0))
        return {0, 0};

    // ── Large→Large fast path ───────────────────────────────────────
    // Enter when old is large and new size is above the downgrade threshold.
    // Sizes between kLargeDowngradeThreshold and kMaxPooledBlockBytes stay
    // large to avoid copying back and forth across the boundary.
    if (new_bytes > kLargeDowngradeThreshold &&
        PoolHandleWord::valid(cached_packed) &&
        PoolHandleWord::size_class(cached_packed) == PoolHandleWord::kLargeDescriptorClass) {

        std::uint64_t packed = 0;
        if (__builtin_expect(!handle_table_.lookup_and_lock(h, &packed), 0)) return {0, 0};

        // Wait for any in-flight validated madvise to finish.
        if (__builtin_expect(handle_table_.has_resize_bit(h), 0)) {
            handle_table_.unlock_handle(h, packed);
            while (handle_table_.has_resize_bit(h))
                rinne_spin_pause();
            if (__builtin_expect(!handle_table_.lookup_and_lock(h, &packed), 0)) return {0, 0};
        }

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslab = PoolHandleWord::slab_index(packed);
        std::uint32_t dstripe = PoolHandleWord::stripe_offset(packed);

        std::uint8_t* ddata = __atomic_load_n(&dsc.meta[dslab].data, __ATOMIC_ACQUIRE);
        if (__builtin_expect(!ddata, 0)) {
            handle_table_.unlock_handle(h, packed);
            return {0, 0};
        }

        LargeDescriptor desc;
        std::memcpy(&desc, ddata + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    sizeof(LargeDescriptor));

        const std::uint32_t new_used = pagesForBytes(new_bytes);

        if (new_used <= desc.reserved_pages) {
            large_diag_.realloc_inplace.fetch_add(1, std::memory_order_relaxed);
            const std::uint32_t old_used = desc.used_pages;
            desc.used_pages = new_used;
            std::memcpy(ddata + std::size_t(dstripe) * sizeof(LargeDescriptor),
                        &desc, sizeof(LargeDescriptor));
            handle_table_.unlock_handle(h, packed);

            if (new_used < old_used) {
                const std::uint32_t granule = std::max(1u, desc.reserved_pages >> 4);
                const std::uint32_t old_end = (old_used + granule - 1) / granule * granule;
                const std::uint32_t new_end = (new_used + granule - 1) / granule * granule;
                if (new_end < old_end) {
                    void* maddr = static_cast<std::uint8_t*>(desc.ptr)
                                + std::size_t(new_end) * kLargePageBytes;
                    std::size_t mlen = std::size_t(old_end - new_end) * kLargePageBytes;
                    rinne_decommit_validated(maddr, mlen, this, h, new_used, desc.ptr);
                }
            }

            return {h, packed};
        }

        large_diag_.realloc_cross_tier.fetch_add(1, std::memory_order_relaxed);
        const std::uint32_t new_reserved = reservationPagesForUsed(new_used);
        const int new_tier = tierForReservedPages(new_reserved);

        void* new_region = obtainLargeRegion(new_tier, new_reserved);
        if (!new_region) {
            handle_table_.unlock_handle(h, packed);
            return {0, 0};
        }

        {
            std::size_t copy_sz = std::size_t(desc.used_pages) * kLargePageBytes;
            DIAG_TIMER_START();
            std::memcpy(new_region, desc.ptr, copy_sz);
            DIAG_TIMER_ADD(large_diag_.memcpy_ns);
#ifdef POOL_DIAG
            large_diag_.memcpy_bytes.fetch_add(copy_sz, std::memory_order_relaxed);
#endif
        }

        const int old_tier = tierForReservedPages(desc.reserved_pages);
        void* old_ptr = desc.ptr;
        std::uint32_t old_reserved = desc.reserved_pages;

        desc.ptr = new_region;
        desc.used_pages = new_used;
        desc.reserved_pages = new_reserved;
        std::memcpy(ddata + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        handle_table_.set_address(h, static_cast<std::uint8_t*>(new_region));
        handle_table_.unlock_handle(h, packed);
        releaseLargeRegion(old_ptr, old_tier, old_reserved);
        return {h, packed};
    }

    if (!new_is_large && PoolHandleWord::valid(cached_packed)) {
        if (PoolHandleWord::size_class(cached_packed) == new_ci)
            return {h, cached_packed};
    }

    // ── Step 1: Alloc new (locked) ───────────────────────────────

    // Prefetch h's HT cell — alloc work below gives DRAM time to respond.
    handle_table_.prefetch_for_key(h);

    Handle new_h;
    std::uint64_t new_packed;
    std::uint8_t* new_dst;
    std::size_t copy_bytes;
    ReverseHandle* new_rev_slot;   // published only after the fill; see Reallocate's comment

    if (new_is_large) {
        const std::uint32_t used_pages = pagesForBytes(new_bytes);
        const std::uint32_t reserved_pages = reservationPagesForUsed(used_pages);
        const int tier = tierForReservedPages(reserved_pages);

        SizeClass& dsc = sc_[PoolHandleWord::kLargeDescriptorClass];
        std::uint64_t dslot = dsc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t dslab = dslot >> kSlabShift;
        std::uint32_t dstripe = static_cast<std::uint32_t>(dslot & kSlabMask);
        ensureSlabCommitted(dsc, dslab);

        new_packed = PoolHandleWord::pack(
            PoolHandleWord::kLargeDescriptorClass, dslab, dstripe);

        void* region = obtainLargeRegion(tier, reserved_pages);
        if (region == nullptr) return {0, 0};

        new_h = handle_table_.insert(new_packed,
                                             static_cast<std::uint8_t*>(region));

        std::uint8_t* dslab_data = __atomic_load_n(&dsc.meta[dslab].data, __ATOMIC_ACQUIRE);
        LargeDescriptor desc{region, used_pages, reserved_pages};
        std::memcpy(dslab_data + std::size_t(dstripe) * sizeof(LargeDescriptor),
                    &desc, sizeof(LargeDescriptor));

        new_rev_slot = &slab_rev(dsc, dslab)[dstripe];   // published after the fill

        new_dst = static_cast<std::uint8_t*>(region);
        copy_bytes = std::size_t(used_pages) * kLargePageBytes;
    } else {
        SizeClass& new_sc = sc_[new_ci];
        if (__builtin_expect(new_sc.blocks_per_slab == 0, 0)) return {0, 0};

        std::uint64_t new_slot = new_sc.next_slot.fetch_add(1, std::memory_order_relaxed);
        std::uint64_t new_slab = new_slot >> kSlabShift;
        std::uint32_t new_stripe = static_cast<std::uint32_t>(new_slot & kSlabMask);
        ensureSlabCommitted(new_sc, new_slab);

        new_packed = PoolHandleWord::pack(new_ci, new_slab, new_stripe);
        new_dst = slab_data(new_sc, new_slab)
                + static_cast<std::size_t>(new_stripe) * new_sc.block_size;
        new_h = handle_table_.insert(new_packed, new_dst);
        new_rev_slot = &slab_rev(new_sc, new_slab)[new_stripe];  // published after the fill
        copy_bytes = new_sc.block_size;
    }

    // ── Step 2: Lock old h, copy data, inline dealloc ────────────
    const std::uint64_t h_hash = HandleTable::hash_key(h);

    {
    std::uint64_t packed = 0;
    if (!handle_table_.lookup_and_remove(h, &packed, h_hash)) {
        // No copy on this path: the block is final, so publish it now or compaction can
        // never reach it. See the comment on Reallocate for the measured defect.
        __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                         __ATOMIC_RELEASE);
        return {new_h, new_packed};
    }
    if (!PoolHandleWord::valid(packed)) {
        __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                         __ATOMIC_RELEASE);
        handle_table_.recycle_index(h);
        return {new_h, new_packed};
    }

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    SizeClass& sc = sc_[ci];

    std::uint64_t freed_slab = PoolHandleWord::slab_index(packed);
    std::uint32_t freed_stripe = PoolHandleWord::stripe_offset(packed);

    // ── Capture large descriptor before slab work can overwrite it ──
    void* old_large_ptr = nullptr;
    std::uint32_t old_large_reserved = 0;
    int old_large_tier = -1;

    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        std::uint8_t* ddata = __atomic_load_n(&sc.meta[freed_slab].data, __ATOMIC_ACQUIRE);
        if (ddata) {
            LargeDescriptor desc;
            std::memcpy(&desc, ddata + std::size_t(freed_stripe) * sc.block_size,
                        sizeof(LargeDescriptor));
            old_large_ptr = desc.ptr;
            old_large_reserved = desc.reserved_pages;
            old_large_tier = tierForReservedPages(old_large_reserved);
        }
    }

    std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);

    // nt_copy old → new.
    {
        std::uint8_t* old_src;
        std::size_t old_usable;
        if (old_large_ptr) {
            old_src = static_cast<std::uint8_t*>(old_large_ptr);
            old_usable = std::size_t(old_large_reserved) * kLargePageBytes;
        } else {
            old_src = slab_data(sc, freed_slab)
                    + static_cast<std::size_t>(freed_stripe) * sc.block_size;
            old_usable = sc.block_size;
        }
        const std::size_t n_copy = std::min(old_usable, copy_bytes);
        // DIAGNOSTIC (RINNE_REALLOC_AUDIT=1): axiom measured ReallocatePacked losing buffer
        // content -- growing 4288->4304 bytes dropped 530 of 927 set bits, PARTIAL not total.
        // The copy LENGTH is provably correct, so either the SOURCE mutates while we copy
        // (something relocating or reusing the block while its handle sits removed) or the
        // copy does not land. Checksum source before, source after, destination after: that
        // distinguishes the two in one run. Off unless the env var is set.
        static const bool rr_audit = [] {
            const char* e = std::getenv("RINNE_REALLOC_AUDIT");
            return e && e[0] == '1';
        }();
        if (rr_audit) {
            // SAMPLED, not full-block: hashing ~4KB three times per realloc dropped write
            // throughput 1.4M -> 566k/s and the bug stopped reproducing (was 3/3 under
            // scheduler=none). 64 strided samples still span the buffer, and the observed
            // damage covers ~57% of it, so a miss is unlikely.
            const std::size_t step = n_copy > 64 ? (n_copy / 64) : 1;
            std::uint64_t sb = 0;
            for (std::size_t i = 0; i < n_copy; i += step) sb = sb * 1315423911u + old_src[i];
            nt_copy(new_dst, old_src, n_copy);
            std::uint64_t sa = 0, da = 0;
            for (std::size_t i = 0; i < n_copy; i += step) sa = sa * 1315423911u + old_src[i];
            for (std::size_t i = 0; i < n_copy; i += step) da = da * 1315423911u + new_dst[i];
            if (sb != sa) {
                std::fprintf(stderr, "[rinne] REALLOC SOURCE MUTATED DURING COPY: bytes=%zu "
                    "oldclass=%u newclass=%u freed_slab=%llu freed_stripe=%u base=%llu\n",
                    n_copy, ci, new_ci, (unsigned long long)freed_slab, freed_stripe,
                    (unsigned long long)base);
                std::abort();
            }
            if (da != sa) {
                std::fprintf(stderr, "[rinne] REALLOC COPY DID NOT LAND: bytes=%zu "
                    "oldclass=%u newclass=%u\n", n_copy, ci, new_ci);
                std::abort();
            }
        } else {
            nt_copy(new_dst, old_src, n_copy);
        }
    }

    // THE BLOCK IS NOW FILLED -- only now is it safe for the donor scan to see it and move
    // it. Every return below this point is covered by this single store.
    __atomic_store_n(new_rev_slot, static_cast<ReverseHandle>(new_h),
                     __ATOMIC_RELEASE);

    // ── slab-0 free ──────────────────────────────────────────────
    if (freed_slab == base) {
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        return {new_h, new_packed};
    }

    // ── cross-slab — scan bitmap for donor, pull ─────────────────
    {
        int tid = -1;
        unsigned transient_retries = 0;

#ifdef RINNE_NO_DONOR
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        (void)tid;
        return {new_h, new_packed};
#endif

    realloc_acquire_base:
        base = sc.slab_base_index.load(std::memory_order_acquire);
        if (freed_slab <= base) {
            if (freed_slab == base)
                gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
            handle_table_.recycle_index(h);
            if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
            return {new_h, new_packed};
        }

        std::uint8_t* base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_ACQUIRE);
        if (__builtin_expect(!base_data, 0)) { rinne_spin_pause(); goto realloc_acquire_base; }

        tid = acquireScanSlot();

        base_data = __atomic_load_n(&sc.meta[base].data, __ATOMIC_SEQ_CST);
        if (__builtin_expect(!base_data, 0)) {
            releaseScanSlot(tid);
            rinne_spin_pause();
            goto realloc_acquire_base;
        }

        std::uint64_t* bm = reinterpret_cast<std::uint64_t*>(base_data - sc.rev_bytes_per_slab - kBitmapBytesPerSlab);
        ReverseHandle* rev =
            reinterpret_cast<ReverseHandle*>(base_data - sc.rev_bytes_per_slab);

        Handle H_move = 0;
        std::uint32_t donor_stripe = 0;
        bool had_transient_skip = false;
        bool had_pin_skip = false;

        {
        std::uint32_t cursor_pos = sc.scan_cursor.load(std::memory_order_relaxed);
        std::uint32_t start_word = cursor_pos / 64;

        for (std::uint32_t i = 0; i < kBitmapWordsPerSlab; ++i) {
            std::uint32_t wi = (start_word + i) % kBitmapWordsPerSlab;
            std::uint64_t word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
            std::uint64_t live_bits = ~word;

            while (live_bits != 0) {
                std::uint32_t bit_idx = __builtin_ctzll(live_bits);
                std::uint32_t stripe = wi * 64 + bit_idx;
                std::uint64_t lock_bit = 1ULL << (stripe % 64);
                std::uint32_t lock_wi = stripe / 64;

                std::uint64_t prev_lock = sc.donor_locks[lock_wi].fetch_or(
                    lock_bit, std::memory_order_acquire);
                if (__builtin_expect(prev_lock & lock_bit, 0)) {
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                word = __atomic_load_n(&bm[wi], __ATOMIC_ACQUIRE);
                if (word & (1ULL << bit_idx)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t candidate = __atomic_load_n(&rev[stripe], __ATOMIC_ACQUIRE);
                if (candidate == 0) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                if (!handle_table_.try_lock(candidate)) {
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_transient_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }

                std::uint64_t donor_packed = handle_table_.read_locked(candidate);
                if (is_handle_pinned(handle_table_,candidate)) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    had_pin_skip = true;
                    live_bits &= live_bits - 1;
                    continue;
                }
                if (PoolHandleWord::size_class(donor_packed) != ci ||
                    PoolHandleWord::slab_index(donor_packed) != base ||
                    PoolHandleWord::stripe_offset(donor_packed) != stripe) {
                    handle_table_.unlock_handle(candidate, donor_packed);
                    sc.donor_locks[lock_wi].fetch_and(~lock_bit, std::memory_order_release);
                    live_bits &= live_bits - 1;
                    continue;
                }

                H_move = candidate;
                donor_stripe = stripe;
                goto realloc_found_donor;
            }
        }
        }

        // Scan exhausted.
        releaseScanSlot(tid);
        if (had_transient_skip && !had_pin_skip) {
            // Transient skips are other threads' momentary donor/handle locks.
            // Retrying forever assumes one of them always wins; with many
            // concurrent movers over a nearly drained base slab none did
            // (2026-09-16 5B load: 12 route/partition workers at 100% CPU here
            // for minutes, no progress, foreground stopped). Bounded retry,
            // then leave the hole: the gap path below is the same legitimate
            // outcome as "nothing to pull" and a later mover fills it.
            if (++transient_retries < kDonorTransientRetryLimit) {
                donorRetryBackoff(transient_retries);
                goto realloc_acquire_base;
            }
        }
        // Pinned donors — ghost the slab, retry with new base
        if (had_pin_skip) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base == base) {
                publishDonorTerritory(sc, base + 1);
                if (sc.slab_base_index.compare_exchange_strong(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw)
                        sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
                }
            }
            goto realloc_acquire_base;
        }
        // No pins, no transient — just gap and return
        gapBaseSlabEntry(sc, freed_slab, freed_stripe, h, 0);
        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);
        return {new_h, new_packed};

    realloc_found_donor:
        // Ghost slab protocol: same as Deallocate path.

        std::uint8_t* src = base_data + static_cast<std::size_t>(donor_stripe) * sc.block_size;
        std::uint8_t* dst = slab_data(sc, freed_slab)
                          + static_cast<std::size_t>(freed_stripe) * sc.block_size;
        nt_copy(dst, src, sc.block_size);

        {
            std::uint8_t* addr = dst;
            if (ci == PoolHandleWord::kLargeDescriptorClass) {
                LargeDescriptor desc;
                std::memcpy(&desc, dst, sizeof(LargeDescriptor));
                addr = static_cast<std::uint8_t*>(desc.ptr);
            }
            handle_table_.update_and_unlock(H_move, packed, addr);
        }

        __atomic_store_n(&slab_rev(sc, freed_slab)[freed_stripe],
                         static_cast<ReverseHandle>(H_move), __ATOMIC_RELEASE);

        std::uint32_t d_word_idx = donor_stripe / 64;
        std::uint64_t d_bit = 1ULL << (donor_stripe % 64);
        __atomic_fetch_or(&bm[d_word_idx], d_bit, __ATOMIC_RELEASE);
        sc.donor_locks[d_word_idx].fetch_and(~d_bit, std::memory_order_release);

        releaseScanSlot(tid);

        handle_table_.recycle_index(h);
        if (old_large_ptr) releaseLargeRegion(old_large_ptr, old_large_tier, old_large_reserved);

        std::uint32_t prev = sc.meta[base].freed_count.fetch_add(
            1, std::memory_order_acq_rel);
        if (__builtin_expect(prev + 1 == sc.blocks_per_slab, 0)) {
            std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
            if (old_base <= base) publishDonorTerritory(sc, base + 1);
            while (old_base <= base) {
                if (sc.slab_base_index.compare_exchange_weak(old_base, base + 1,
                        std::memory_order_release, std::memory_order_relaxed)) {
                    sc.scan_cursor.store(0, std::memory_order_relaxed);
                    for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw) sc.donor_locks[lw].store(0, std::memory_order_relaxed);
                    sc.decommit_cursor.store(0, std::memory_order_relaxed);
                    bump_compaction_epoch();
    
                }
            }
            decommitSlab(sc, base);
        } else if (!maybeCloseFrontierTail(sc, base, prev + 1)) {
            advanceScanCursor(sc, base);
        }
    }
    }

    return {new_h, new_packed};
}

#ifndef TRIM_DEFER_STRIPES
#define TRIM_DEFER_STRIPES 64
#endif

// ─── advanceScanCursor ──────────────────────────────────────────────
//
// Sequential compaction cursor. Always advances scan_cursor past
// freed leading stripes so donor scans start at the drain front.
//
// With ACTIVE_TRIM: when the gap between scan_cursor and
// decommit_cursor reaches TRIM_DEFER_STRIPES, flush the deferred
// range in a single rinne_decommit — one madvise, one IPI.

void PoolAllocator::advanceScanCursor(SizeClass& sc, std::uint64_t slab) {
    const int tid = acquireScanSlot();
    std::uint8_t* data = __atomic_load_n(&sc.meta[slab].data, __ATOMIC_SEQ_CST);
    if (!data) {
        releaseScanSlot(tid);
        return;
    }

    std::uint64_t* bm = reinterpret_cast<std::uint64_t*>(
        data - sc.rev_bytes_per_slab - kBitmapBytesPerSlab);

    // ── Advance scan_cursor past freed stripes ──────────────────
    for (;;) {
        std::uint32_t cur = sc.scan_cursor.load(std::memory_order_acquire);
        if (cur >= sc.blocks_per_slab) break;

        std::uint64_t word = __atomic_load_n(&bm[cur / 64], __ATOMIC_RELAXED);
        if (!(word & (1ULL << (cur % 64)))) break;

        std::uint32_t end = cur + 1;
        while (end < sc.blocks_per_slab) {
            word = __atomic_load_n(&bm[end / 64], __ATOMIC_RELAXED);
            if (!(word & (1ULL << (end % 64)))) break;
            ++end;
        }

        if (!sc.scan_cursor.compare_exchange_strong(cur, end,
                std::memory_order_release, std::memory_order_relaxed))
            continue;
        break;
    }

#ifdef ACTIVE_TRIM
    // ── Per-page decommit with epoch+address range check ────────
    // We publish block base addresses, but a block of size bs could
    // straddle into the next page. Expand the check range by bs-1
    // on the low side so we catch any block whose bytes touch the page.
    const std::size_t bs = sc.block_size;
    const std::size_t ps = page_size_;
    const std::uintptr_t data_addr = reinterpret_cast<std::uintptr_t>(data);
    const std::uintptr_t first_aligned = (data_addr + ps - 1) & ~(ps - 1);

    std::uint32_t scan = sc.scan_cursor.load(std::memory_order_acquire);
    std::uint32_t dc   = sc.decommit_cursor.load(std::memory_order_relaxed);

    if (scan - dc < TRIM_DEFER_STRIPES) {
        releaseScanSlot(tid);
        return;
    }

    std::uintptr_t old_end = data_addr + static_cast<std::size_t>(dc)   * bs;
    std::uintptr_t new_end = data_addr + static_cast<std::size_t>(scan) * bs;

    std::uintptr_t pg_lo = old_end & ~(ps - 1);
    std::uintptr_t pg_hi = new_end & ~(ps - 1);
    if (pg_lo < first_aligned) pg_lo = first_aligned;
    if (pg_hi <= pg_lo) goto trim_done;

    {
        std::uintptr_t trimmed_up_to = pg_lo;

        for (std::uintptr_t page = pg_lo; page < pg_hi; page += ps) {
            rinne_decommit(reinterpret_cast<void*>(page), ps);
            if (page + ps > trimmed_up_to) trimmed_up_to = page + ps;
        }

        if (trimmed_up_to > pg_lo) {
            std::uint32_t new_dc = static_cast<std::uint32_t>(
                (trimmed_up_to - data_addr) / bs);
            if (new_dc > dc)
                sc.decommit_cursor.compare_exchange_strong(dc, new_dc,
                    std::memory_order_release, std::memory_order_relaxed);
        }
    }
    trim_done: ;
#endif  // ACTIVE_TRIM
    releaseScanSlot(tid);
}

// ─── decommitSlab ───────────────────────────────────────────────────
//
// All handles in this slab were individually verified (rc==0 + LOCK_BIT)
// before relocation — but that verification races the biased pin's
// store-buffer window: a reader that pinned during a relocation's
// pin-check may still be reading the moved block's OLD bytes here. The
// ghost-slab protocol promises those bytes stay valid until such readers
// drain. So the slab is NOT madvised now: it is parked on the ghost list
// and reclaimed by drainGhostSlabs() once every rev-map entry (the last
// handle to occupy each stripe) has been observed unpinned after a
// membarrier. Only relocated-out stripes still carry a handle here —
// app-freed stripes were rev-cleared at free time (gapBaseSlabEntry).

__attribute__((noinline))
void PoolAllocator::decommitSlab(SizeClass& sc, std::uint64_t slab) {
#ifdef RINNE_NO_DECOMMIT
    (void)sc; (void)slab; return;  // diagnostic: slab stays committed forever
#endif
    std::uint8_t* d = __atomic_load_n(&sc.meta[slab].data, __ATOMIC_ACQUIRE);
    if (!d) return;

    std::uint8_t* slab_base = d - sc.rev_bytes_per_slab - kBitmapBytesPerSlab;
    std::size_t claim_bytes = (sc.mmap_bytes_per_slab + page_size_ - 1) & ~(page_size_ - 1);

    // Retire the publication, then wait for every metadata hazard that may
    // still hold the old bitmap/rev-map address. Reusable hazard slots avoid
    // the old monotonically assigned thread IDs overflowing a fixed array.
    // The seq_cst publish/recheck protocol closes both orderings: an earlier
    // scanner is visible here, while a later scanner must observe nullptr.
    __atomic_store_n(&sc.meta[slab].data, static_cast<std::uint8_t*>(nullptr),
                     __ATOMIC_SEQ_CST);
    for (int id = 0; id < kMaxScanThreads; ++id) {
        while (scan_flags_[id].active.load(std::memory_order_seq_cst) != 0)
            rinne_spin_pause();
    }

    // Park the region on the ghost list. The node overwrites the slab's
    // dead bitmap area (region is still committed); the rev map above it
    // stays intact for the drain gate. Retirement is unique (exactly one
    // thread sees freed_count reach blocks_per_slab), so we own the region.
    auto* node = reinterpret_cast<GhostSlabNode*>(slab_base);
    node->claim_bytes = claim_bytes;
    node->ci = static_cast<std::uint32_t>(&sc - sc_.data());
    node->blocks = sc.blocks_per_slab;
    {
        std::uint8_t expected = 0;
        while (!ghost_list_lock_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
            expected = 0;
            rinne_spin_pause();
        }
        node->next = ghost_head_.load(std::memory_order_relaxed);
        ghost_head_.store(slab_base, std::memory_order_relaxed);
        ghost_list_lock_.store(0, std::memory_order_release);
    }
    ghost_pending_.fetch_add(1, std::memory_order_relaxed);
    ghost_pending_bytes_.fetch_add(claim_bytes, std::memory_order_relaxed);

    drainGhostSlabs();
}

// ─── drainGhostSlabs ────────────────────────────────────────────────
//
// Single-flight reclaim of parked ghost slabs. One membarrier per round
// makes every raced pin store visible AND guarantees any pin taken after
// it translates to the handle's current (post-relocation) address — so a
// stripe whose rev handle is observed unpinned here can never again have
// a stale reader, and is retired for good (rev entry cleared). A slab
// whose stripes are all retired is madvised synchronously and only then
// pushed to the class's VA freelist (push-before-madvise would let
// ensureSlabCommitted hand the region out while pages still vanish).
// Slabs with surviving pins stay parked for the next round: reclaim is
// deferred, never skipped.

void PoolAllocator::drainGhostSlabs() {
    if (ghost_head_.load(std::memory_order_relaxed) == nullptr) return;

    std::uint8_t expected = 0;
    if (!ghost_drain_lock_.compare_exchange_strong(expected, 1,
            std::memory_order_acquire, std::memory_order_relaxed))
        return;  // another drainer is active; our node waits for the next round

    // Detach the whole list.
    std::uint8_t* list = nullptr;
    {
        expected = 0;
        while (!ghost_list_lock_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
            expected = 0;
            rinne_spin_pause();
        }
        list = ghost_head_.load(std::memory_order_relaxed);
        ghost_head_.store(nullptr, std::memory_order_relaxed);
        ghost_list_lock_.store(0, std::memory_order_release);
    }

    if (list) {
        pool_membarrier();

        std::uint8_t* keep_head = nullptr;
        std::uint8_t* keep_tail = nullptr;
        while (list) {
            auto* node = reinterpret_cast<GhostSlabNode*>(list);
            std::uint8_t* next = node->next;
            ReverseHandle* rev =
                reinterpret_cast<ReverseHandle*>(list + kBitmapBytesPerSlab);

            std::uint32_t blocked = 0;
            HandleEntry* arena = handle_table_.get_arena();
            for (std::uint32_t u = 0; u < node->blocks; ++u) {
                std::uint64_t hd = __atomic_load_n(&rev[u], __ATOMIC_ACQUIRE);
                if (hd == 0) continue;
                // Direct pin reads (not is_handle_pinned): the single
                // membarrier above covers this whole round; a per-entry
                // barrier would be pure waste here.
                std::uint64_t lp = arena[hd].local_pins.load(std::memory_order_acquire);
                if ((lp & 0xFFFFFFFFULL) != 0 || handle_table_.rc_read(hd) != 0) {
                    ++blocked;
                } else {
                    __atomic_store_n(&rev[u], ReverseHandle{0},
                                     __ATOMIC_RELAXED);
                }
            }

            if (blocked != 0) {
                node->next = keep_head;
                keep_head = list;
                if (!keep_tail) keep_tail = list;
            } else {
                SizeClass& sc = sc_[node->ci];
                std::size_t claim_bytes = node->claim_bytes;
                ::madvise(list, claim_bytes, MADV_DONTNEED);
                {
                    std::uint8_t e2 = 0;
                    while (!sc.va_free_lock.compare_exchange_weak(e2, 1, std::memory_order_acquire)) {
                        e2 = 0;
                        rinne_spin_pause();
                    }
                    *reinterpret_cast<std::uint8_t**>(list) = sc.va_free_head;
                    sc.va_free_head = list;
                    sc.va_free_count.fetch_add(1, std::memory_order_relaxed);
                    sc.va_free_lock.store(0, std::memory_order_release);
                }
                ghost_pending_.fetch_sub(1, std::memory_order_relaxed);
                ghost_pending_bytes_.fetch_sub(claim_bytes,
                                               std::memory_order_relaxed);
#ifdef POOL_DIAG
                sc.slabs_reclaimed.fetch_add(1, std::memory_order_relaxed);
#endif
            }
            list = next;
        }

        // Re-park survivors (in front of anything appended meanwhile).
        if (keep_head) {
            expected = 0;
            while (!ghost_list_lock_.compare_exchange_weak(expected, 1, std::memory_order_acquire)) {
                expected = 0;
                rinne_spin_pause();
            }
            reinterpret_cast<GhostSlabNode*>(keep_tail)->next =
                ghost_head_.load(std::memory_order_relaxed);
            ghost_head_.store(keep_head, std::memory_order_relaxed);
            ghost_list_lock_.store(0, std::memory_order_release);
        }
    }

    ghost_drain_lock_.store(0, std::memory_order_release);
}

// ─── maybeCloseFrontierTail ─────────────────────────────────────────
//
// Slabs behind the allocation frontier were fully handed out by the bump
// pointer, so the freed_count == blocks_per_slab trigger eventually reclaims
// them. The CURRENT frontier slab of a class that stops receiving
// allocations can never satisfy that trigger: only (next_slot & kSlabMask)
// of its slots were ever handed out. Once every handed-out slot has been
// freed, close the slab by CASing next_slot forward to the next slab
// boundary. A successful CAS proves the allocated count we compared against
// was exact, that no in-flight writer exists (all counted slots were already
// freed, and each free happens-after its block's last use), and that no
// allocation can land here afterwards (next_slot is monotonic). The slab is
// then dead: advance base and decommit exactly like the full-slab path.
//
// Guarded by RINNE_TAIL_DECOMMIT_MIN_BYTES so tiny hot slabs (a class
// oscillating around a few live blocks) are not closed and re-faulted
// repeatedly.
bool PoolAllocator::maybeCloseFrontierTail(SizeClass& sc, std::uint64_t slab,
                                           std::uint32_t freed_now) {
    if (static_cast<std::uint64_t>(freed_now) * sc.block_size <
        static_cast<std::uint64_t>(RINNE_TAIL_DECOMMIT_MIN_BYTES)) {
        return false;
    }

    std::uint64_t ns = sc.next_slot.load(std::memory_order_acquire);
    if ((ns >> kSlabShift) != slab) return false;  // not the frontier slab
    if (freed_now != static_cast<std::uint32_t>(ns & kSlabMask)) {
        return false;  // live (or not-yet-freed) blocks remain
    }

    std::uint64_t closed = (slab + 1) << kSlabShift;
    if (!sc.next_slot.compare_exchange_strong(ns, closed,
            std::memory_order_acq_rel, std::memory_order_relaxed)) {
        return false;  // racing allocation won; its eventual free re-arms this check
    }

    std::uint64_t old_base = sc.slab_base_index.load(std::memory_order_acquire);
    if (old_base <= slab) publishDonorTerritory(sc, slab + 1);
    while (old_base <= slab) {
        if (sc.slab_base_index.compare_exchange_weak(old_base, slab + 1,
                std::memory_order_release, std::memory_order_relaxed)) {
            sc.scan_cursor.store(0, std::memory_order_relaxed);
            for (std::uint32_t lw = 0; lw < SizeClass::kLockBitmapWords; ++lw)
                sc.donor_locks[lw].store(0, std::memory_order_relaxed);
            sc.decommit_cursor.store(0, std::memory_order_relaxed);
            bump_compaction_epoch();
        }
    }
    decommitSlab(sc, slab);
    return true;
}

void PoolAllocator::TryRelocateOnRelease(Handle h) {
#ifdef RINNE_NO_RELREL
    (void)h; return;
#endif
    std::uint64_t packed = 0;
    if (!handle_table_.try_load(h, &packed)) return;
    if (!PoolHandleWord::valid(packed)) return;

    std::uint32_t ci = PoolHandleWord::size_class(packed);
    SizeClass& sc = sc_[ci];
    std::uint64_t slab = PoolHandleWord::slab_index(packed);
    std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);

    if (slab >= base) return;

    if (!handle_table_.try_lock(h)) return;
    packed = handle_table_.read_locked(h);

    slab = PoolHandleWord::slab_index(packed);
    base = sc.slab_base_index.load(std::memory_order_acquire);
    if (slab >= base) {
        handle_table_.unlock_handle(h, packed);
        return;
    }

    if (is_handle_pinned(handle_table_,h)) {
        handle_table_.unlock_handle(h, packed);
        return;
    }

    std::uint32_t old_stripe = PoolHandleWord::stripe_offset(packed);
    std::uint8_t* old_data = __atomic_load_n(&sc.meta[slab].data, __ATOMIC_ACQUIRE);
    if (!old_data) {
        handle_table_.unlock_handle(h, packed);
        return;
    }

    std::uint64_t new_slot = sc.next_slot.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t new_slab = new_slot >> kSlabShift;
    std::uint32_t new_stripe = static_cast<std::uint32_t>(new_slot & kSlabMask);
    ensureSlabCommitted(sc, new_slab);

    std::uint8_t* src = old_data + static_cast<std::size_t>(old_stripe) * sc.block_size;
    std::uint8_t* dst = slab_data(sc, new_slab)
                      + static_cast<std::size_t>(new_stripe) * sc.block_size;
    std::memcpy(dst, src, sc.block_size);

    std::uint8_t* new_addr = dst;
    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        LargeDescriptor desc;
        std::memcpy(&desc, dst, sizeof(LargeDescriptor));
        new_addr = static_cast<std::uint8_t*>(desc.ptr);
    }

    std::uint64_t new_packed = PoolHandleWord::pack(ci, new_slab, new_stripe);
    handle_table_.update_and_unlock(h, new_packed, new_addr);

    __atomic_store_n(&slab_rev(sc, new_slab)[new_stripe],
                     static_cast<ReverseHandle>(h), __ATOMIC_RELEASE);

    std::uint64_t* bm = slab_bitmap(sc, slab);
    std::uint32_t word_idx = old_stripe / 64;
    std::uint64_t bit = 1ULL << (old_stripe % 64);
    __atomic_fetch_or(&bm[word_idx], bit, __ATOMIC_RELEASE);

    std::uint32_t prev = sc.meta[slab].freed_count.fetch_add(
        1, std::memory_order_acq_rel);
    if (__builtin_expect(prev + 1 == sc.blocks_per_slab, 0)) {
        decommitSlab(sc, slab);
    }
}

// ─── Legacy pointer API ─────────────────────────────────────────────

const std::uint8_t* PoolAllocator::LoadRead(Handle h) const {
    if (!h) return nullptr;
    return handle_table_.read_address(h);
}

std::uint8_t* PoolAllocator::LoadWrite(Handle h) {
    if (!h) return nullptr;
    return handle_table_.read_address(h);
}

std::size_t PoolAllocator::GetBlockSize(Handle h) const {
    if (!h) return 0;
    std::uint64_t packed = 0;
    if (!handle_table_.lookup(h, &packed)) return 0;
    std::uint32_t ci = PoolHandleWord::size_class(packed);
    if (ci == PoolHandleWord::kLargeDescriptorClass) {
        const SizeClass& sc = sc_[ci];
        std::uint64_t slab = PoolHandleWord::slab_index(packed);
        std::uint32_t stripe = PoolHandleWord::stripe_offset(packed);
        std::uint8_t* data = __atomic_load_n(&sc.meta[slab].data, __ATOMIC_ACQUIRE);
        if (!data) return 0;
        LargeDescriptor desc;
        std::memcpy(&desc, data + std::size_t(stripe) * sizeof(LargeDescriptor),
                    sizeof(LargeDescriptor));
        return std::size_t(desc.used_pages) * kLargePageBytes;
    }
    return PoolHandleWord::block_size_for_class(ci);
}

// ─── Diagnostics ────────────────────────────────────────────────────

PoolAllocator::DiagStats PoolAllocator::GetDiag(std::uint32_t ci) const {
    DiagStats d{};
    if (ci >= kNumSizeClasses) return d;
    const SizeClass& sc = sc_[ci];
    std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);
    d.total_slabs = 0;
    d.live_slabs = 0;
#ifdef POOL_DIAG
    d.pulls = sc.pulls.load(std::memory_order_relaxed);
    d.front_deletes = sc.front_deletes.load(std::memory_order_relaxed);
    d.non_front_deletes = sc.non_front_deletes.load(std::memory_order_relaxed);
    d.pull_attempts = sc.pull_attempts.load(std::memory_order_relaxed);
    d.slabs_reclaimed = sc.slabs_reclaimed.load(std::memory_order_relaxed);
#endif
    d.slab_base_index = base;
    d.mmap_bytes_per_slab = sc.mmap_bytes_per_slab;
    d.rev_bytes_per_slab = sc.rev_bytes_per_slab;
    d.blocks_per_slab = sc.blocks_per_slab;
    return d;
}

PoolAllocator::MemoryStats PoolAllocator::GetMemoryStats() {
    MemoryStats out;
    out.megaslab_reserved_bytes =
        static_cast<std::uint64_t>(MegaslabPool::kNumMegaslabs) *
        MegaslabPool::kMegaslabSize;

    for (std::size_t ci = 1; ci < kNumSizeClasses; ++ci) {
        SizeClass& sc = sc_[ci];
        if (sc.block_size == 0 || sc.meta == nullptr) continue;
        out.meta_reserved_bytes += kMetaArenaBytes;

        const std::uint64_t next_slot =
            sc.next_slot.load(std::memory_order_acquire);
        if (next_slot == 0) continue;
        const std::uint64_t slab_limit =
            (next_slot + kSlabMask) >> kSlabShift;
        const std::uint64_t highwater_raw =
            slab_limit * static_cast<std::uint64_t>(sizeof(SlabMeta));
        out.meta_highwater_bytes +=
            (highwater_raw + page_size_ - 1) & ~(page_size_ - 1);

        for (std::uint64_t slab = 0; slab < slab_limit; ++slab) {
            const auto data = reinterpret_cast<std::uintptr_t>(
                __atomic_load_n(&sc.meta[slab].data, __ATOMIC_ACQUIRE));
            if (data > kSlabInstalling) {
                ++out.active_slab_count;
                out.active_slab_bytes +=
                    (sc.mmap_bytes_per_slab + page_size_ - 1) &
                    ~(page_size_ - 1);
            }
        }

        const std::uint64_t recycled =
            sc.va_free_count.load(std::memory_order_relaxed);
        out.recycled_slab_count += recycled;
        out.recycled_slab_bytes += recycled *
            ((sc.mmap_bytes_per_slab + page_size_ - 1) & ~(page_size_ - 1));
    }

    out.ghost_slab_count = ghost_pending_.load(std::memory_order_relaxed);
    out.ghost_slab_bytes =
        ghost_pending_bytes_.load(std::memory_order_relaxed);

    for (int i = 0; i < MegaslabPool::kNumMegaslabs; ++i) {
        const std::uint64_t cursor =
            megapool_.cursors[i].load(std::memory_order_relaxed);
        if (cursor == 0) continue;
        ++out.megaslabs_with_claims;
        out.megaslab_claimed_bytes +=
            std::min<std::uint64_t>(cursor, MegaslabPool::kMegaslabSize);
    }

    for (int tier = 0; tier < kLargeTiers; ++tier) {
        LargeTierState& state = large_tiers_[tier];
        while (state.lock.exchange(1, std::memory_order_acquire) != 0) {
            while (state.lock.load(std::memory_order_relaxed) != 0)
                rinne_spin_pause();
        }
        const std::uint64_t live = state.live_count;
        const std::uint64_t cached = state.count;
        const std::uint64_t stack_highwater = state.high_water_count;
        const std::uint64_t capacity = state.capacity;
        state.lock.store(0, std::memory_order_release);

        const std::uint64_t region_bytes =
            (static_cast<std::uint64_t>(kMinLargeReservationPages) << tier) *
            kLargePageBytes;
        out.large_live_regions += live;
        out.large_live_reserved_bytes += live * region_bytes;
        out.large_cached_regions += cached;
        out.large_cached_reserved_bytes += cached * region_bytes;
        out.large_stack_reserved_bytes += capacity * sizeof(void*);
        const std::uint64_t stack_raw = stack_highwater * sizeof(void*);
        out.large_stack_highwater_bytes +=
            (stack_raw + page_size_ - 1) & ~(page_size_ - 1);
    }
    return out;
}

// ─── TrimMemory ─────────────────────────────────────────────────────
//
// With megaslabs, trim just releases meta arena pages for expired slabs.

void PoolAllocator::TrimMemory() {
    drainGhostSlabs();
    for (std::size_t c = 1; c < kNumSizeClasses; ++c) {
        SizeClass& sc = sc_[c];
        if (sc.block_size == 0 || !sc.meta) continue;

        // MADV_DONTNEED on meta pages below slab_base_index.
        std::uint64_t base = sc.slab_base_index.load(std::memory_order_acquire);
        std::size_t meta_free_bytes = base * sizeof(SlabMeta);
        std::size_t meta_page = meta_free_bytes & ~(page_size_ - 1);
        if (meta_page > 0) {
            rinne_decommit(sc.meta, meta_page);
        }
    }
}

}  // namespace axiom
