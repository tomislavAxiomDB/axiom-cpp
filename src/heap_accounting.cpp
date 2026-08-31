#include "heap_accounting.h"

#include <cstdlib>
#include <malloc.h>
#include <mutex>

namespace axiom {

namespace {

struct Counters {
    std::mutex mutex;
    TrackedHeapSnapshot snapshot;
};

Counters& HeapCounters() {
    static Counters counters;
    return counters;
}

struct AllocationFootprint {
    uint64_t usable = 0;
    uint64_t chunk = 0;
};

AllocationFootprint Footprint(void* pointer) noexcept {
    if (pointer == nullptr) return {};
    const uint64_t usable = malloc_usable_size(pointer);
    const size_t raw_size = *(reinterpret_cast<const size_t*>(pointer) - 1);
    return {usable, raw_size & ~static_cast<size_t>(0x7)};
}

TrackedHeapAllocationStats& Category(TrackedHeapSnapshot& snapshot,
                                     TrackedHeapTag tag) noexcept {
    const size_t index = static_cast<size_t>(tag);
    if (index >= snapshot.categories.size()) std::abort();
    return snapshot.categories[index];
}

void AddAllocation(TrackedHeapAllocationStats& stats,
                   uint64_t requested_bytes,
                   const AllocationFootprint& footprint) noexcept {
    stats.current_requested_bytes += requested_bytes;
    stats.current_usable_bytes += footprint.usable;
    stats.current_chunk_bytes += footprint.chunk;
    ++stats.current_allocations;
    ++stats.allocation_calls;
    stats.peak_requested_bytes = std::max(
        stats.peak_requested_bytes, stats.current_requested_bytes);
    stats.peak_usable_bytes = std::max(
        stats.peak_usable_bytes, stats.current_usable_bytes);
    stats.peak_chunk_bytes = std::max(
        stats.peak_chunk_bytes, stats.current_chunk_bytes);
    stats.peak_allocations = std::max(
        stats.peak_allocations, stats.current_allocations);
}

void RemoveAllocation(TrackedHeapAllocationStats& stats,
                      uint64_t requested_bytes,
                      const AllocationFootprint& footprint) noexcept {
    if (stats.current_requested_bytes < requested_bytes ||
        stats.current_usable_bytes < footprint.usable ||
        stats.current_chunk_bytes < footprint.chunk ||
        stats.current_allocations == 0) {
        std::abort();
    }
    stats.current_requested_bytes -= requested_bytes;
    stats.current_usable_bytes -= footprint.usable;
    stats.current_chunk_bytes -= footprint.chunk;
    --stats.current_allocations;
    ++stats.deallocation_calls;
}

}  // namespace

void RecordTrackedHeapAllocation(TrackedHeapTag tag, void* pointer,
                                 uint64_t requested_bytes) noexcept {
    if (pointer == nullptr) return;
    const AllocationFootprint footprint = Footprint(pointer);
    auto& counters = HeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    AddAllocation(Category(counters.snapshot, tag), requested_bytes,
                  footprint);
    AddAllocation(counters.snapshot.total, requested_bytes, footprint);
    ++counters.snapshot.sequence;
}

void RecordTrackedHeapDeallocation(TrackedHeapTag tag, void* pointer,
                                   uint64_t requested_bytes) noexcept {
    if (pointer == nullptr) return;
    const AllocationFootprint footprint = Footprint(pointer);
    auto& counters = HeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    RemoveAllocation(Category(counters.snapshot, tag), requested_bytes,
                     footprint);
    RemoveAllocation(counters.snapshot.total, requested_bytes, footprint);
    ++counters.snapshot.sequence;
}

TrackedHeapSnapshot GetTrackedHeapSnapshot() noexcept {
    auto& counters = HeapCounters();
    std::lock_guard<std::mutex> lock(counters.mutex);
    return counters.snapshot;
}

}  // namespace axiom
