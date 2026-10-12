#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

namespace axiom {

// Allocation-side ownership for transient heap memory which is not
// represented by the persistent TRL topology or BucketMetadata containers.
// Each counter records requested bytes, malloc_usable_size(), and the complete
// glibc chunk size so the latter can be subtracted directly from mallinfo2's
// uordblks without treating an admission reservation as an allocation. Chunk
// bytes are unavailable (zero) under replacement allocators; requested and
// usable bytes remain accounted. Check glibc_chunk_bytes_available first.
struct HeapAllocationFootprint {
    uint64_t usable = 0;
    uint64_t chunk = 0;
};
bool GlibcChunkAccountingAvailable() noexcept;
HeapAllocationFootprint GetHeapAllocationFootprint(void* pointer) noexcept;

enum class TrackedHeapTag : uint8_t {
    kRouteDirectScratch = 0,
    kRouteProducerStaging,
    kRunMetadataIo,
    kRangeTombstones,
    kRangeTombstoneIo,
    kPhysicalFiles,
    kSnapshotReaders,
    kCount,
};

inline constexpr size_t kTrackedHeapTagCount =
    static_cast<size_t>(TrackedHeapTag::kCount);

struct TrackedHeapAllocationStats {
    uint64_t current_requested_bytes = 0;
    uint64_t current_usable_bytes = 0;
    uint64_t current_chunk_bytes = 0;
    uint64_t peak_requested_bytes = 0;
    uint64_t peak_usable_bytes = 0;
    uint64_t peak_chunk_bytes = 0;
    uint64_t current_allocations = 0;
    uint64_t peak_allocations = 0;
    uint64_t allocation_calls = 0;
    uint64_t deallocation_calls = 0;
};

struct TrackedHeapSnapshot {
    bool glibc_chunk_bytes_available = false;
    // Incremented while holding the same mutex as the category counters.
    // Equal sequences around mallinfo2() prove that both observations name
    // the same allocation state.
    uint64_t sequence = 0;
    TrackedHeapAllocationStats total;
    std::array<TrackedHeapAllocationStats, kTrackedHeapTagCount> categories{};

    TrackedHeapAllocationStats Total() const noexcept {
        return total;
    }

    const TrackedHeapAllocationStats& Get(TrackedHeapTag tag) const noexcept {
        return categories[static_cast<size_t>(tag)];
    }
};

void RecordTrackedHeapAllocation(TrackedHeapTag tag, void* pointer,
                                 uint64_t requested_bytes) noexcept;
void RecordTrackedHeapDeallocation(TrackedHeapTag tag, void* pointer,
                                   uint64_t requested_bytes) noexcept;
TrackedHeapSnapshot GetTrackedHeapSnapshot() noexcept;

template <typename T, TrackedHeapTag Tag>
class TrackedHeapAllocator {
public:
    using value_type = T;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal = std::true_type;

    TrackedHeapAllocator() noexcept = default;
    template <typename U>
    TrackedHeapAllocator(const TrackedHeapAllocator<U, Tag>&) noexcept {}

    [[nodiscard]] T* allocate(std::size_t count) {
        T* pointer = std::allocator<T>{}.allocate(count);
        RecordTrackedHeapAllocation(
            Tag, pointer, static_cast<uint64_t>(count) * sizeof(T));
        return pointer;
    }

    void deallocate(T* pointer, std::size_t count) noexcept {
        RecordTrackedHeapDeallocation(
            Tag, pointer, static_cast<uint64_t>(count) * sizeof(T));
        std::allocator<T>{}.deallocate(pointer, count);
    }

    template <typename U>
    struct rebind {
        using other = TrackedHeapAllocator<U, Tag>;
    };
};

template <typename T, typename U, TrackedHeapTag Tag>
bool operator==(const TrackedHeapAllocator<T, Tag>&,
                const TrackedHeapAllocator<U, Tag>&) noexcept {
    return true;
}

template <typename T, typename U, TrackedHeapTag Tag>
bool operator!=(const TrackedHeapAllocator<T, Tag>&,
                const TrackedHeapAllocator<U, Tag>&) noexcept {
    return false;
}

template <typename T, TrackedHeapTag Tag>
using TrackedHeapVector = std::vector<T, TrackedHeapAllocator<T, Tag>>;

}  // namespace axiom
