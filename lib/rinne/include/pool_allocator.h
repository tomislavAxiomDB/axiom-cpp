#ifndef AXIOM_POOL_ALLOCATOR_H
#define AXIOM_POOL_ALLOCATOR_H

#include "handle_table.h"
#include "pin_table.h"

#include <array>
#include <atomic>
#include <sched.h>
#include <cstddef>
#include <cstdint>

namespace axiom {

// ─── Size-class table ───────────────────────────────────────────────
namespace pool_handle_detail {
[[nodiscard]] inline constexpr std::array<std::size_t, 256> make_block_bytes_for_class() {
    std::array<std::size_t, 256> a{};
    a[0] = 0;
    std::size_t i = 1;
    for (std::size_t s = 16; s <= 1024; s += 16) a[i++] = s;
    for (std::size_t s = 1056; s <= 2048; s += 32) a[i++] = s;
    for (std::size_t s = 2112; s <= 4096; s += 64) a[i++] = s;
    for (std::size_t s = 4224; s <= 8192; s += 128) a[i++] = s;
    for (std::size_t s = 8448; s <= 16384; s += 256) a[i++] = s;
    for (std::size_t s = 16896; s <= 32768; s += 512) a[i++] = s;
    for (std::size_t k = 0; k < 30; ++k) a[i++] = 33792 + k * 1024;
    a[i++] = 16;
    return a;
}
}  // namespace pool_handle_detail

// ─── Packed handle word ─────────────────────────────────────────────
struct PoolHandleWord {
    // Bit 63 = LOCK_BIT, bit 62 = RESIZE_BIT (in handle_table.h).
    // Packed values must never set bits 62-63.
    static constexpr int kStripeBits = 16, kSlabBits = 37, kClassBits = 8;
    static constexpr std::uint64_t kStripeMask = (1ULL << kStripeBits) - 1;
    static constexpr std::uint64_t kSlabMask = (1ULL << kSlabBits) - 1;
    static constexpr std::uint64_t kClassMask = (1ULL << kClassBits) - 1;
    static constexpr int kStripeShift = 0, kSlabShift = 16, kClassShift = 54;
    static_assert(kStripeBits + kSlabBits <= 53,
                  "Slab field must not reach bit 53");

    static constexpr auto kBlockBytesForClass = pool_handle_detail::make_block_bytes_for_class();
    static constexpr std::uint32_t kLargeDescriptorClass = 255;
    static constexpr std::size_t kMaxPooledBlockBytes = kBlockBytesForClass[254];
    static constexpr std::size_t kMaxSlabSpanBytes = (1ULL << kStripeBits) * 16;

    [[nodiscard]] static constexpr bool valid(std::uint64_t w) { return (w >> kClassShift) > 0; }

    [[nodiscard]] static constexpr std::uint64_t pack(std::uint32_t sc, std::uint64_t slab, std::uint32_t stripe) {
        return ((static_cast<std::uint64_t>(sc) & kClassMask) << kClassShift) |
               ((slab & kSlabMask) << kSlabShift) |
               (static_cast<std::uint64_t>(stripe) & kStripeMask);
    }
    [[nodiscard]] static constexpr std::uint32_t size_class(std::uint64_t w) { return (w >> kClassShift) & kClassMask; }
    [[nodiscard]] static constexpr std::uint64_t slab_index(std::uint64_t w) { return (w >> kSlabShift) & kSlabMask; }
    [[nodiscard]] static constexpr std::uint32_t stripe_offset(std::uint64_t w) { return w & kStripeMask; }
    [[nodiscard]] static constexpr std::size_t block_size_for_class(std::uint32_t c) {
        return c < 256 ? kBlockBytesForClass[c] : 0;
    }
    [[nodiscard]] static constexpr std::uint32_t smallest_class_at_least(std::size_t bytes) {
        if (bytes == 0 || bytes > kMaxPooledBlockBytes) return 0;
        if (bytes <= 1024) return static_cast<std::uint32_t>((bytes + 15) >> 4);
        unsigned r = static_cast<unsigned>(63 - __builtin_clzll(bytes - 1)) - 9;
        unsigned shift = 4 + r;
        return static_cast<std::uint32_t>(
            (32 + 32 * r) + ((bytes - (std::size_t(512) << r) + (std::size_t(1) << shift) - 1) >> shift));
    }
};

// ─── Slab metadata ──────────────────────────────────────────────────
struct SlabMeta {
    std::uint8_t* data = nullptr;
    std::atomic<std::uint32_t> freed_count{0};
    std::uint32_t _pad = 0;
};

// ─── Megaslab pool ──────────────────────────────────────────────────
#ifndef NUM_MEGASLABS
#define NUM_MEGASLABS 256
#endif

struct MegaslabPool {
    static constexpr std::size_t kMegaslabSize = 1ULL << 30;
    static constexpr int kNumMegaslabs = NUM_MEGASLABS;

    std::uint8_t* bases[kNumMegaslabs] = {};
    std::atomic<std::size_t> cursors[kNumMegaslabs] = {};
    std::atomic<int> current_idx{0};

    std::uint8_t* claim(std::size_t nbytes);
};

// ─── Large-allocation types ────────────────────────────────────────
struct alignas(16) LargeDescriptor {
    void*         ptr            = nullptr;
    std::uint32_t used_pages     = 0;
    std::uint32_t reserved_pages = 0;
};
static_assert(sizeof(LargeDescriptor) == 16,
    "LargeDescriptor must equal class-255 block size");

struct alignas(64) LargeTierState {
    std::atomic<std::uint32_t> lock{0};
    void**        stack    = nullptr;
    std::uint32_t count    = 0;
    std::uint32_t capacity = 0;
    std::uint32_t live_count = 0;
    std::uint32_t high_water_count = 0;
};

// ─── Pool allocator ─────────────────────────────────────────────────

#ifndef BLOCKS_PER_SLAB
#define BLOCKS_PER_SLAB 1024
#endif

// Frontier-tail reclaim threshold: a quiescent class's final (partially
// allocated) slab is closed and decommitted once all its handed-out blocks
// are freed AND the dead span is at least this large. Below the threshold a
// tail slab holds only a few touched pages — not worth a madvise, and
// closing tiny hot slabs would thrash (close on last free, page-fault on
// next alloc).
#ifndef RINNE_TAIL_DECOMMIT_MIN_BYTES
#define RINNE_TAIL_DECOMMIT_MIN_BYTES (64 * 1024)
#endif

class PoolAllocator {
    friend struct DecommitQueue;
public:
    using Handle = std::uint64_t;
    // Runtime handles expose only a 31-bit id (see rinne_rt.cpp::hid), so the
    // slab reverse map does not need a 64-bit cell for each block.
    using ReverseHandle = std::uint32_t;
    static constexpr Handle kNull = 0;

    explicit PoolAllocator(std::size_t min_slab_bytes = 0, std::size_t max_slab_bytes = 0);
    ~PoolAllocator();

    PoolAllocator(const PoolAllocator&) = delete;
    PoolAllocator& operator=(const PoolAllocator&) = delete;

    const HandleTable& handle_table() const { return handle_table_; }
    HandleTable& handle_table() { return handle_table_; }
    PinRegistry& pin_registry() { return pin_registry_; }
    std::uint64_t sc_base_index(std::uint32_t ci) const {
        return sc_[ci].slab_base_index.load(std::memory_order_relaxed);
    }
    std::uint64_t sc_frontier(std::uint32_t ci) const {
        return sc_[ci].next_slot.load(std::memory_order_relaxed) >> kSlabShift;
    }
    std::uint64_t compaction_epoch() const {
        return compaction_epoch_.load(std::memory_order_relaxed);
    }
    void bump_compaction_epoch();
    std::uint64_t class_info(std::uint32_t ci) const {
        return class_info_[ci].load(std::memory_order_acquire);
    }
    std::uint64_t ghost_pending() const {
        return ghost_pending_.load(std::memory_order_relaxed);
    }
    std::uint64_t sc_ghost_count(std::uint32_t ci) const {
        const SizeClass& sc = sc_[ci];
        if (!sc.meta) return 0;
        uint64_t base = sc.slab_base_index.load(std::memory_order_relaxed);
        uint64_t ghosts = 0;
        for (uint64_t s = 0; s < base; s++)
            if (slab_data(sc, s) != nullptr) ghosts++;
        return ghosts;
    }
    // Diagnostic: committed (data != nullptr) slabs across [0, frontier],
    // split at the compaction base. below_base = ghosts; at_or_above = the
    // active window (fully live, partially freed, or awaiting reclaim).
    struct CommittedSlabs { std::uint64_t below_base = 0; std::uint64_t at_or_above = 0; };
    CommittedSlabs sc_committed_slabs(std::uint32_t ci) const {
        const SizeClass& sc = sc_[ci];
        CommittedSlabs out;
        if (!sc.meta) return out;
        const uint64_t base = sc.slab_base_index.load(std::memory_order_relaxed);
        const uint64_t frontier = sc.next_slot.load(std::memory_order_relaxed) >> kSlabShift;
        for (uint64_t s = 0; s <= frontier; s++) {
            if (slab_data(sc, s) != nullptr) {
                if (s < base) out.below_base++;
                else out.at_or_above++;
            }
        }
        return out;
    }
    const MegaslabPool& megapool() const { return megapool_; }

    [[nodiscard]] Handle Allocate(std::size_t bytes);
    [[nodiscard]] Handle AllocateInit(std::size_t bytes,
                                      const void* src, std::size_t copy_len);
    [[nodiscard]] Handle Reallocate(Handle h, std::size_t new_bytes);
    void Deallocate(Handle h);
    void PrefetchForDeallocate(Handle h) const { handle_table_.prefetch_for_key(h); }

    // Packed-value API (used by direct pool-API benchmarks, not the LLVM pass)
    struct Allocation { Handle handle; std::uint64_t packed; };
    struct ReadResult { bool ok; std::uint64_t packed; };

    [[nodiscard]] Allocation AllocatePacked(std::size_t bytes);
    [[nodiscard]] Allocation AllocatePackedInit(std::size_t bytes,
                                                const void* src, std::size_t copy_len);
    [[nodiscard]] Allocation ReallocatePacked(Handle h, std::uint64_t cached_packed,
                                              std::size_t new_bytes);
    void DeallocatePacked(Handle h, std::uint64_t cached_packed);
    [[nodiscard]] ReadResult Read(Handle h, std::uint64_t cached_packed,
                                  std::size_t offset, std::size_t count, void* out) const;
    [[nodiscard]] ReadResult ReadSeqlock(Handle h, std::uint64_t cached_packed,
                                         std::size_t offset, std::size_t count, void* out) const;
    [[nodiscard]] ReadResult Write(Handle h, std::uint64_t cached_packed,
                                   std::size_t offset, std::size_t count, const void* in);

    // Translation alone does not protect the address from donor relocation.
    // Hold a pin/handle lock for the entire raw access, or use Read/Write to
    // copy while the allocator holds that lock internally.
    [[nodiscard]] const std::uint8_t* LoadRead(Handle h) const;
    [[nodiscard]] std::uint8_t* LoadWrite(Handle h);
    [[nodiscard]] std::size_t GetBlockSize(Handle h) const;

    void TryRelocateOnRelease(Handle h);

    struct DiagStats {
        std::size_t total_slabs;
        std::size_t live_slabs;
        std::uint64_t pulls;
        std::uint64_t front_deletes;
        std::uint64_t non_front_deletes;
        std::uint64_t pull_attempts;
        std::uint64_t slabs_reclaimed;
        std::uint64_t slab_base_index;
        std::size_t mmap_bytes_per_slab;
        std::size_t rev_bytes_per_slab;
        std::uint32_t blocks_per_slab;
    };
    [[nodiscard]] DiagStats GetDiag(std::uint32_t sc_idx) const;

    // Read-only logical allocator ledger. Resident bytes are deliberately not
    // estimated here: all Rinne VMAs carry ownership names and the process
    // memory sampler reads their exact RSS from /proc/self/smaps. These fields
    // explain the allocator geometry behind those resident pages without
    // double-counting them as a second physical-memory total.
    struct MemoryStats {
        std::uint64_t active_slab_count = 0;
        std::uint64_t active_slab_bytes = 0;
        std::uint64_t ghost_slab_count = 0;
        std::uint64_t ghost_slab_bytes = 0;
        std::uint64_t recycled_slab_count = 0;
        std::uint64_t recycled_slab_bytes = 0;
        std::uint64_t megaslab_reserved_bytes = 0;
        std::uint64_t megaslab_claimed_bytes = 0;
        std::uint64_t megaslabs_with_claims = 0;
        std::uint64_t meta_reserved_bytes = 0;
        std::uint64_t meta_highwater_bytes = 0;
        std::uint64_t large_live_regions = 0;
        std::uint64_t large_live_reserved_bytes = 0;
        std::uint64_t large_cached_regions = 0;
        std::uint64_t large_cached_reserved_bytes = 0;
        std::uint64_t large_stack_reserved_bytes = 0;
        std::uint64_t large_stack_highwater_bytes = 0;
    };
    [[nodiscard]] MemoryStats GetMemoryStats();

    void TrimMemory();

    struct LargeDiag {
        std::atomic<std::uint64_t> cache_hits{0};
        std::atomic<std::uint64_t> cache_misses{0};
        std::atomic<std::uint64_t> realloc_inplace{0};
        std::atomic<std::uint64_t> realloc_cross_tier{0};
#ifdef POOL_DIAG
        std::atomic<std::uint64_t> mmap_ns{0};
        std::atomic<std::uint64_t> madvise_ns{0};
        std::atomic<std::uint64_t> memcpy_ns{0};
        std::atomic<std::uint64_t> memcpy_bytes{0};
        std::atomic<std::uint64_t> lock_spins{0};
        std::atomic<std::uint64_t> read_calls{0};
        std::atomic<std::uint64_t> write_calls{0};
        std::atomic<std::uint64_t> decommit_queue_depth{0};
        std::atomic<std::uint64_t> decommit_drain_calls{0};
        std::atomic<std::uint64_t> validated_decommit_fired{0};
        std::atomic<std::uint64_t> validated_decommit_skipped{0};
        std::atomic<std::uint64_t> donor_scan_iters{0};
#endif
    };
    mutable LargeDiag large_diag_;

private:
    static constexpr std::size_t kMetaArenaBytes = 1ULL << 30;
    static constexpr std::uint32_t kSlabBlocks = BLOCKS_PER_SLAB;
    static_assert((kSlabBlocks & (kSlabBlocks - 1)) == 0, "BLOCKS_PER_SLAB must be power of 2");
    static constexpr int kSlabShift = __builtin_ctz(kSlabBlocks);
    static constexpr std::uint64_t kSlabMask = kSlabBlocks - 1;
    static constexpr std::size_t kBitmapBytesPerSlab = kSlabBlocks / 8;
    static constexpr std::uint32_t kBitmapWordsPerSlab = kBitmapBytesPerSlab / sizeof(std::uint64_t);

    static constexpr std::uint32_t kLargePageBytes           = 4096;
    static constexpr std::uint32_t kMinLargeReservationPages = 32;
    static constexpr std::size_t   kMinLargeReservationBytes =
        std::size_t(kMinLargeReservationPages) * kLargePageBytes;
    static constexpr int kLargeTiers = 25;
    static constexpr std::size_t kMaxLargeAllocBytes =
        (std::size_t(kMinLargeReservationPages) << (kLargeTiers - 1)) / 2
        * std::size_t(kLargePageBytes);
    static constexpr std::size_t kLargeDowngradeThreshold = 32768;

#ifndef LARGE_FREE_LIMIT_BYTES
#define LARGE_FREE_LIMIT_BYTES (4ULL << 40)
#endif
    static constexpr std::size_t kLargeFreeLimit = LARGE_FREE_LIMIT_BYTES;

    static constexpr int kMaxScanThreads = 256;
    struct alignas(64) ScanFlag {
        std::atomic<std::uint32_t> active{0};
    };
    mutable ScanFlag scan_flags_[kMaxScanThreads];
    int acquireScanSlot() const {
        for (;;) {
            for (int id = 0; id < kMaxScanThreads; ++id) {
                std::uint32_t expected = 0;
                if (scan_flags_[id].active.compare_exchange_weak(
                        expected, 1, std::memory_order_seq_cst,
                        std::memory_order_seq_cst)) {
                    return id;
                }
            }
            rinne_spin_pause();
        }
    }

    void releaseScanSlot(int id) const {
        scan_flags_[id].active.store(0, std::memory_order_seq_cst);
    }
    // Donor-scan retry bound for transient-only skips (see Reallocate).
    // Legitimate contention clears in microseconds; this is orders of
    // magnitude above it and only converts a livelock into a left hole.
    static constexpr unsigned kDonorTransientRetryLimit = 256;
    static void donorRetryBackoff(unsigned attempt) {
        if (attempt < 32) { rinne_spin_pause(); return; }
        sched_yield();
    }

    struct alignas(256) SizeClass {
        std::size_t block_size = 0;
        SlabMeta* meta = nullptr;
        std::size_t rev_bytes_per_slab = 0;
        std::size_t slab_bytes = 0;
        std::size_t mmap_bytes_per_slab = 0;
        std::uint32_t blocks_per_slab = 0;
        std::uint32_t _pad0 = 0;

        alignas(64) std::atomic<std::uint64_t> next_slot{0};

        alignas(64) std::atomic<std::uint64_t> slab_base_index{0};

        alignas(64) std::atomic<std::uint32_t> scan_cursor{0};
        std::atomic<std::uint32_t> decommit_cursor{0};

        static constexpr std::uint32_t kLockBitmapWords = kSlabBlocks / 64;
        alignas(64) std::atomic<std::uint64_t> donor_locks[kLockBitmapWords] = {};

        // Recycled slab VA. The megapool is bump-only — claimed VA never
        // returns — so decommitted slab regions are kept on a per-class
        // freelist and reused by ensureSlabCommitted before claiming fresh
        // arena. Without this, slab churn (full-free + frontier-tail closes)
        // burns the finite megaslab budget monotonically. Intrusive list:
        // the next pointer lives in the region's first 8 bytes (touching one
        // page of an otherwise-decommitted region). Spinlock-guarded — these
        // ops are per-slab-lifecycle, not per-block.
        alignas(64) std::atomic<std::uint8_t> va_free_lock{0};
        std::uint8_t* va_free_head = nullptr;
        std::atomic<std::uint64_t> va_free_count{0};

#ifdef POOL_DIAG
        std::atomic<std::uint64_t> pulls{0};
        std::atomic<std::uint64_t> front_deletes{0};
        std::atomic<std::uint64_t> non_front_deletes{0};
        std::atomic<std::uint64_t> pull_attempts{0};
        std::atomic<std::uint64_t> slabs_reclaimed{0};
#endif
    };

    static constexpr std::size_t kNumSizeClasses = 1ULL << PoolHandleWord::kClassBits;

    static std::uint8_t* slab_data(const SizeClass& sc, std::uint64_t slab_idx) {
        return __atomic_load_n(&sc.meta[slab_idx].data, __ATOMIC_ACQUIRE);
    }

    static std::uint64_t* slab_bitmap(const SizeClass& sc, std::uint64_t slab_idx) {
        std::uint8_t* d = slab_data(sc, slab_idx);
        return reinterpret_cast<std::uint64_t*>(d - sc.rev_bytes_per_slab - kBitmapBytesPerSlab);
    }

    static ReverseHandle* slab_rev(const SizeClass& sc, std::uint64_t slab_idx) {
        std::uint8_t* d = slab_data(sc, slab_idx);
        return reinterpret_cast<ReverseHandle*>(d - sc.rev_bytes_per_slab);
    }

    static ReverseHandle* slab_rev(const SizeClass& sc, std::uint8_t* data) {
        return reinterpret_cast<ReverseHandle*>(data - sc.rev_bytes_per_slab);
    }

    // Hot data first: class_info_ accessed on every pin.
    // Packed per-class: [63]=compaction_active, [62:0]=base_index.
    alignas(64) std::atomic<std::uint64_t> class_info_[256] = {};
    alignas(64) std::atomic<std::uint64_t> compaction_epoch_{0};

    // ── Deferred ghost-slab reclaim ──────────────────────────────────
    // A fully-drained slab is NOT madvised at retirement. The ghost-slab
    // protocol tolerates a reader that raced a relocation's pin-check and
    // still reads the moved block's OLD bytes; such a reader holds a pin
    // on the moved handle for the whole access, and the dead slab's rev
    // map still names that handle for the stripe (gap-fills only target
    // slabs above base, so a retiring slab's rev entries are final).
    // The slab is parked on ghost_head_ and reclaimed by drainGhostSlabs()
    // once every non-zero rev entry has been observed unpinned at least
    // once after a membarrier. Sticky per stripe: post-membarrier, a fresh
    // pin can only translate to the handle's current location, so one
    // unpinned observation retires the stripe forever. Reclaim is
    // deferred, never skipped — the RSS bound is preserved.
    // The node lives in the dead region's own (still-committed) bitmap
    // area; the list needs no external allocation.
    struct GhostSlabNode {
        std::uint8_t* next;
        std::size_t   claim_bytes;
        std::uint32_t ci;
        std::uint32_t blocks;
    };
    static_assert(sizeof(GhostSlabNode) <= kBitmapBytesPerSlab,
                  "ghost node must fit in the dead slab's bitmap area");
    alignas(64) std::atomic<std::uint8_t> ghost_list_lock_{0};
    std::atomic<std::uint8_t*> ghost_head_{nullptr};
    std::atomic<std::uint8_t> ghost_drain_lock_{0};
    std::atomic<std::uint64_t> ghost_pending_{0};
    std::atomic<std::uint64_t> ghost_pending_bytes_{0};
    void drainGhostSlabs();

    std::array<SizeClass, kNumSizeClasses> sc_;
    MegaslabPool megapool_;
    PinRegistry pin_registry_;
    LargeTierState large_tiers_[kLargeTiers];

    void initSlabPolicy();
    void ensureSlabCommitted(SizeClass& sc, std::uint64_t slab_idx);
    // Raise class_info_[ci]'s donor base (never lowers it); see pool_allocator.cpp.
    void raiseClassInfoBase(std::uint32_t ci, std::uint64_t base);
    // Publish next_base as donor territory and complete a membarrier; call
    // before the slab_base_index CAS that makes next_base the donor slab.
    void publishDonorTerritory(SizeClass& sc, std::uint64_t next_base);
    __attribute__((noinline)) void decommitSlab(SizeClass& sc, std::uint64_t slab);
    // Slab-tail reclaim: close + decommit the frontier slab of a quiescent
    // class once every slot the bump pointer handed out there has been freed.
    // Returns true if the slab was closed (caller skips cursor advance).
    bool maybeCloseFrontierTail(SizeClass& sc, std::uint64_t slab, std::uint32_t freed_now);
    void advanceScanCursor(SizeClass& sc, std::uint64_t slab);
    void gapBaseSlabEntry(SizeClass& sc, std::uint64_t slab, std::uint32_t stripe,
                          Handle h, std::uint64_t h_hash);

    [[nodiscard]] std::uint8_t* resolveHandle(std::uint64_t packed_word) const;

    static constexpr std::uint32_t pagesForBytes(std::size_t bytes) {
        return static_cast<std::uint32_t>(
            (bytes + kLargePageBytes - 1) / kLargePageBytes);
    }
    static constexpr std::uint32_t roundUpPow2U32(std::uint32_t x) {
        return x <= 1 ? 1u : (1u << (32 - __builtin_clz(x - 1)));
    }
    static constexpr std::uint32_t reservationPagesForUsed(std::uint32_t used_pages) {
        std::uint32_t r = roundUpPow2U32(used_pages) * 2u;
        return r < kMinLargeReservationPages ? kMinLargeReservationPages : r;
    }
    static constexpr int tierForReservedPages(std::uint32_t reserved_pages) {
        return __builtin_ctz(reserved_pages) - __builtin_ctz(kMinLargeReservationPages);
    }

    void  initLargeTiers();
    void* obtainLargeRegion(int tier, std::uint32_t reserved_pages);
    void  releaseLargeRegion(void* ptr, int tier, std::uint32_t reserved_pages);

    mutable HandleTable handle_table_;
    std::size_t page_size_ = 0;
};

}  // namespace axiom
#endif
