#ifndef AXIOM_POOL_ALLOCATOR_H
#define AXIOM_POOL_ALLOCATOR_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include <urcu/list.h>

namespace axiom {

namespace pool_handle_detail {

/// 255 non-zero size classes (indices **1..255** in the handle); index **0** is invalid.
/// Steps: 16 B through 1024 (step 16), 1056–2048 (32), 2112–4096 (64), 4224–8192 (128),
/// 8448–16384 (256), 16896–32768 (512), 33792–64512 (1024). The last tier has 31 steps so the
/// table fits in **255** usable classes (8-bit class with 0 reserved).
[[nodiscard]] inline constexpr std::array<std::size_t, 256> make_block_bytes_for_class() {
    std::array<std::size_t, 256> a{};
    a[0] = 0;
    std::size_t i = 1;
    for (std::size_t s = 16; s <= 1024; s += 16) {
        a[i++] = s;
    }
    for (std::size_t s = 1056; s <= 2048; s += 32) {
        a[i++] = s;
    }
    for (std::size_t s = 2112; s <= 4096; s += 64) {
        a[i++] = s;
    }
    for (std::size_t s = 4224; s <= 8192; s += 128) {
        a[i++] = s;
    }
    for (std::size_t s = 8448; s <= 16384; s += 256) {
        a[i++] = s;
    }
    for (std::size_t s = 16896; s <= 32768; s += 512) {
        a[i++] = s;
    }
    for (std::size_t k = 0; k < 31; ++k) {
        a[i++] = 33792 + k * 1024;
    }
    return a;
}

}  // namespace pool_handle_detail

/// Owns one `mmap` region; lives on the heap behind `std::unique_ptr` so `Slab*` / `data` stay stable
/// while the slab **table** (`deque` of pointers) grows or shrinks. `munmap` is implemented in
/// `pool_allocator.cpp` so this header stays free of `sys/mman.h`.
struct Slab {
    std::uint8_t* data = nullptr;
    std::size_t map_bytes = 0;

    Slab() = default;
    Slab(std::uint8_t* d, std::size_t n);
    Slab(const Slab&) = delete;
    Slab& operator=(const Slab&) = delete;
    Slab(Slab&& o) noexcept;
    Slab& operator=(Slab&& o) noexcept;
    ~Slab();

    void reset() noexcept;

private:
    void unmap() noexcept;
};

/// Packed fields in `handles_` payload (64-bit word), high to low:
/// | 8 size_class | 40 slab_index | 16 stripe |
///
/// - **size_class == 0**: invalid / unused slot (no separate valid bit). Live entries use **1..255**.
/// - **size_class > 0**: block size is **`kBlockBytesForClass[size_class]`** (tiered steps; see
///   `pool_handle_detail::make_block_bytes_for_class`).
/// - **slab_index**: which slab (up to 2^40 slabs; wraparound policy TBD).
/// - **stripe**: slot index within the slab (16 bits → 65536 slots → 1 MiB max slab span at 16 B granularity).
///
/// Pooled blocks are at most **kMaxPooledBlockBytes** (class **255**). Larger requests are **not** represented
/// here; a separate large-allocation path can be added later.
struct PoolHandleWord {
    static constexpr int kStripeBits = 16;
    static constexpr int kSlabBits = 40;
    static constexpr int kClassBits = 8;

    static constexpr std::uint64_t kStripeMask = (1ULL << kStripeBits) - 1;
    static constexpr std::uint64_t kSlabMask = (1ULL << kSlabBits) - 1;
    static constexpr std::uint64_t kClassMask = (1ULL << kClassBits) - 1;

    static constexpr int kStripeShift = 0;
    static constexpr int kSlabShift = 16;
    static constexpr int kClassShift = 56;

    static constexpr std::size_t kStripeBytes = 16;
    /// Lookup: index **0** unused; **1..255** are increasing block sizes (see `make_block_bytes_for_class`).
    static constexpr std::array<std::size_t, 256> kBlockBytesForClass =
        pool_handle_detail::make_block_bytes_for_class();
    /// Largest pooled block size (class **255**).
    static constexpr std::size_t kMaxPooledBlockBytes = kBlockBytesForClass[255];
    static constexpr std::size_t kMaxSlabSpanBytes = (1ULL << kStripeBits) * kStripeBytes;

    static_assert(kBlockBytesForClass[1] == 16, "size class table");
    static_assert(kMaxPooledBlockBytes == 64512, "size class table max");

    [[nodiscard]] static constexpr std::uint64_t pack(std::uint32_t size_class, std::uint64_t slab_index,
                                                      std::uint32_t stripe_offset) {
        return ((static_cast<std::uint64_t>(size_class) & kClassMask) << kClassShift) |
               ((slab_index & kSlabMask) << kSlabShift) |
               (static_cast<std::uint64_t>(stripe_offset) & kStripeMask);
    }

    /// True iff the payload describes a live pooled block (`size_class != 0`).
    [[nodiscard]] static constexpr bool valid(std::uint64_t w) {
        return size_class(w) != 0;
    }
    [[nodiscard]] static constexpr std::uint32_t size_class(std::uint64_t w) {
        return static_cast<std::uint32_t>((w >> kClassShift) & kClassMask);
    }
    [[nodiscard]] static constexpr std::uint64_t slab_index(std::uint64_t w) {
        return (w >> kSlabShift) & kSlabMask;
    }
    [[nodiscard]] static constexpr std::uint32_t stripe_offset(std::uint64_t w) {
        return static_cast<std::uint32_t>(w & kStripeMask);
    }

    /// Block size for `size_class` (0 → 0 invalid).
    [[nodiscard]] static constexpr std::size_t block_size_for_class(std::uint32_t c) {
        return c < 256 ? kBlockBytesForClass[c] : 0;
    }

    /// Smallest non-zero class whose block size is **≥** `bytes`, or **0** if `bytes` is 0 or too large.
    [[nodiscard]] static constexpr std::uint32_t smallest_class_at_least(std::size_t bytes) {
        if (bytes == 0 || bytes > kMaxPooledBlockBytes) {
            return 0;
        }
        for (std::uint32_t c = 1; c < 256; ++c) {
            if (kBlockBytesForClass[c] >= bytes) {
                return c;
            }
        }
        return 0;
    }
};

class PoolAllocator {
public:
    using Handle = std::uint64_t;
    static constexpr Handle kNull = UINT64_MAX;

    /// \param min_slab_bytes Lower bound on mmap slab size (must be a multiple of the OS page size; `0` = one page).
    /// \param max_slab_bytes Upper bound (must be a multiple of page size; `0` = min of 64 KiB and `PoolHandleWord::kMaxSlabSpanBytes`).
    explicit PoolAllocator(std::size_t max_handles = 0, std::size_t min_slab_bytes = 0,
                           std::size_t max_slab_bytes = 0);

    PoolAllocator(const PoolAllocator&) = delete;
    PoolAllocator& operator=(const PoolAllocator&) = delete;
    PoolAllocator(PoolAllocator&&) = delete;
    PoolAllocator& operator=(PoolAllocator&&) = delete;

    [[nodiscard]] Handle Allocate(std::size_t bytes);
    void Deallocate(Handle h);
    void Reallocate(Handle h, std::size_t new_bytes);

    struct ReadGuard {
        [[nodiscard]] const std::uint8_t* data() const { return nullptr; }
        explicit operator bool() const { return false; }
    };

    struct WriteGuard {
        [[nodiscard]] std::uint8_t* data() const { return nullptr; }
        explicit operator bool() const { return false; }
    };

    [[nodiscard]] ReadGuard LoadRead(Handle h) const;
    [[nodiscard]] WriteGuard LoadWrite(Handle h);

    [[nodiscard]] std::size_t GetBlockSize(Handle h) const;

private:
    struct SlabNode {
        std::uint64_t slab_index = 0;
        std::unique_ptr<Slab> slab;
        std::vector<Handle> rev_slots;
        std::vector<std::atomic<std::uint8_t>> slot_locks;
        cds_list_head link;

        SlabNode(std::uint64_t slab_index, std::uint8_t* data, std::size_t slab_bytes,
                 std::uint32_t slots_per_slab);
    };

    struct SizeClass {
        std::size_t block_size = 0;
        std::uint32_t blocks_per_slab = 0;
        std::uint32_t pages_per_slab = 0;
        std::size_t slab_bytes = 0;

        /// Guards only the bump cursor below (short critical section).
        std::mutex bump_mu;

        /// Serializes slab append shape changes (RCU readers stay lock-free).
        std::mutex slab_append_mu;

        /// Bump cursor: next handout is `(next_slab_index, next_stripe_offset)`. Read/update only under
        /// `bump_mu`; slab growth / mmap happens outside after the slot is reserved.
        std::uint64_t next_slab_index = 0;
        std::uint32_t next_stripe_offset = 0;

        /// Logical id floor for the RCU slab list window. Reclaim path will advance this and publish a
        /// matching new list head; readers validate against the effective RCU-visible base.
        std::atomic<std::uint64_t> slab_base_index{0};
        /// Highest slab index published into the RCU list (advisory marker for wait loops).
        std::atomic<std::uint64_t> slab_max_index{0};

        cds_list_head slabs_head;
    };

    static constexpr std::size_t kNumSizeClasses = 1ULL << PoolHandleWord::kClassBits;
    std::array<SizeClass, kNumSizeClasses> size_class_table_;

    void initSlabPolicy(std::size_t min_slab_bytes, std::size_t max_slab_bytes);

    [[nodiscard]] Handle newHandle();
    void lockHandleSpin(std::size_t idx);
    void unlockHandleSpin(std::size_t idx);
    void recycleUnusedHandle(Handle h);

    std::size_t max_handles_;
    std::size_t page_size_ = 0;

    std::mutex handles_mu_;
    std::deque<Handle> free_handles_;
    std::deque<std::atomic<std::uint8_t>> handle_spins_;
    std::deque<std::uint64_t> handles_;
};

}  // namespace axiom

#endif
