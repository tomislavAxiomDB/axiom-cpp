#include "heap_accounting.h"

#include <cstdlib>
#include <iostream>
#include <utility>

namespace {

bool SameCurrent(const axiom::TrackedHeapAllocationStats& a,
                 const axiom::TrackedHeapAllocationStats& b) {
    return a.current_requested_bytes == b.current_requested_bytes &&
           a.current_usable_bytes == b.current_usable_bytes &&
           a.current_chunk_bytes == b.current_chunk_bytes &&
           a.current_allocations == b.current_allocations;
}

}  // namespace

int main() {
    using axiom::TrackedHeapTag;
    const auto baseline = axiom::GetTrackedHeapSnapshot();

    {
        axiom::TrackedHeapVector<
            uint64_t, TrackedHeapTag::kRouteProducerStaging> staging;
        staging.resize(65536);
        const auto staged = axiom::GetTrackedHeapSnapshot();
        const auto& staging_stats = staged.Get(
            TrackedHeapTag::kRouteProducerStaging);
        const uint64_t requested = staging.capacity() * sizeof(uint64_t);
        if (staging_stats.current_requested_bytes !=
                baseline.Get(TrackedHeapTag::kRouteProducerStaging)
                        .current_requested_bytes + requested ||
            staging_stats.current_usable_bytes < requested ||
            (staged.glibc_chunk_bytes_available ? staging_stats.current_chunk_bytes < requested
                                               : staging_stats.current_chunk_bytes != 0)) {
            std::cerr << "tracked vector footprint mismatch\n";
            return 1;
        }

        const auto before_move = axiom::GetTrackedHeapSnapshot();
        auto moved = std::move(staging);
        const auto after_move = axiom::GetTrackedHeapSnapshot();
        if (!SameCurrent(before_move.Total(), after_move.Total())) {
            std::cerr << "tracked vector move changed allocation totals\n";
            return 1;
        }
        (void)moved;

        void* direct = nullptr;
        constexpr size_t kDirectBytes = 143360;
        if (posix_memalign(&direct, 4096, kDirectBytes) != 0) return 1;
        axiom::RecordTrackedHeapAllocation(
            TrackedHeapTag::kRouteDirectScratch, direct, kDirectBytes);
        const auto with_direct = axiom::GetTrackedHeapSnapshot();
        if (with_direct.Get(TrackedHeapTag::kRouteDirectScratch)
                    .current_requested_bytes !=
                baseline.Get(TrackedHeapTag::kRouteDirectScratch)
                        .current_requested_bytes + kDirectBytes) {
            std::cerr << "direct allocation was not attributed\n";
            return 1;
        }
        axiom::RecordTrackedHeapDeallocation(
            TrackedHeapTag::kRouteDirectScratch, direct, kDirectBytes);
        std::free(direct);

        axiom::TrackedHeapVector<
            uint8_t, TrackedHeapTag::kRunMetadataIo> runmeta(8u << 20);
        const auto with_runmeta = axiom::GetTrackedHeapSnapshot();
        if (with_runmeta.Get(TrackedHeapTag::kRunMetadataIo)
                    .current_requested_bytes !=
                baseline.Get(TrackedHeapTag::kRunMetadataIo)
                        .current_requested_bytes + runmeta.capacity()) {
            std::cerr << "run metadata allocation was not attributed\n";
            return 1;
        }
    }

    const auto final = axiom::GetTrackedHeapSnapshot();
    if (!SameCurrent(final.Total(), baseline.Total())) {
        std::cerr << "tracked heap ledger did not return to baseline\n";
        return 1;
    }
    for (size_t i = 0; i < axiom::kTrackedHeapTagCount; ++i) {
        if (!SameCurrent(final.categories[i], baseline.categories[i])) {
            std::cerr << "tracked category did not return to baseline\n";
            return 1;
        }
    }

    std::cout << "Tracked heap accounting test passed\n";
    return 0;
}
