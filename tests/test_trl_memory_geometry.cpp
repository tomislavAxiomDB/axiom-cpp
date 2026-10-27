#include "trl_map.h"
#include "handle_table.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>

int main() {
    struct Case {
        uint64_t physical_entries;
        uint32_t contract_k;
        uint8_t expected_bsp;
    };

    // Settled 1B and 5B Workload-A populations. These are deliberately physical
    // routes: distinct hashes govern K, while every physical route consumes
    // packed memory and therefore governs the bsp/la byte exchange.
    // These recorded choices use the production 1024-slot/Rinne layout.
#if !defined(AXIOM_TRLMAP_MALLOC_ENTRIES) && AXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2 == 10
    constexpr std::array<Case, 8> cases{{
        {40'399'724, 35, 25},
        {244'647'627, 35, 28},
        {822'771'840, 35, 30},
        {40'407'725, 35, 25},
        {1'217'465'628, 37, 30},
        {1'333'734'422, 37, 30},
        {2'290'657'411, 37, 31},
        {2'775'289'056, 37, 32},
    }};

    for (const Case& c : cases) {
        const uint8_t got = axiom::TRLMap::MemoryOptimalBitSpacePower(
            c.physical_entries, c.contract_k);
        if (got != c.expected_bsp) {
            std::cerr << "memory-optimal geometry mismatch entries="
                      << c.physical_entries << " K=" << c.contract_k
                      << " expected=" << static_cast<unsigned>(c.expected_bsp)
                      << " got=" << static_cast<unsigned>(got) << '\n';
            return 1;
        }
        if (static_cast<uint32_t>(got) >= c.contract_k) {
            std::cerr << "geometry consumed the required lookahead bit\n";
            return 1;
        }
    }
#endif

    // A whole-segment doubling adds one live handle per new chunk. Derive
    // the crossover from the allocator's actual entry layout, independently
    // of the sizing helper. Just below that population, the payload bit saved
    // by widening cannot pay for the added objects; at equality the existing
    // tie-break prefers the wider quotient. No billion-entry map is allocated.
#ifdef AXIOM_TRLMAP_MALLOC_ENTRIES
    constexpr uint64_t handle_bytes = 0;
#else
    constexpr uint64_t handle_bytes = sizeof(HandleEntry);
#endif
    constexpr uint32_t dense_bsp = std::max(
        30u, axiom::kTrlSlotsPerChunkLog2 + 12u);
    constexpr uint32_t dense_k = dense_bsp + 7u;
    const uint64_t old_chunks = uint64_t{1} <<
        (dense_bsp - axiom::kTrlSlotsPerChunkLog2);
    const uint64_t crossover = old_chunks *
        (sizeof(axiom::Chunk) + sizeof(std::atomic<uint8_t>) + handle_bytes) * 8u;
    if (axiom::TRLMap::MemoryOptimalBitSpacePower(crossover - 1, dense_k) != dense_bsp ||
        axiom::TRLMap::MemoryOptimalBitSpacePower(crossover, dense_k) != dense_bsp + 1 ||
        axiom::TRLMap::MemoryOptimalBitSpacePower(crossover + 1, dense_k) != dense_bsp + 1 ||
        axiom::TRLMap::MemoryOptimalBitSpacePower(crossover + 1, dense_k, dense_bsp) != dense_bsp) {
        std::cerr << "allocator-aware whole-segment crossover changed\n";
        return 1;
    }
    if (static_cast<double>(uint64_t{1} << dense_bsp) *
            axiom::TRLMap::kMemoryOptimalMaxFill !=
        static_cast<double>(crossover)) {
        std::cerr << "capacity preparation disagrees with the sizing crossover\n";
        return 1;
    }

    // Within one allocated segment, adding nominal chunks needs additional
    // locks and handles but no new Chunk array. Charging handles for the
    // unused segment padding would miss this earlier crossover entirely.
    constexpr uint32_t partial_bsp = axiom::kTrlSlotsPerChunkLog2 + 8u;
    constexpr uint32_t partial_k = partial_bsp + 7u;
    constexpr uint64_t partial_chunks = uint64_t{1} << 8;
    const uint64_t partial_crossover = partial_chunks *
        (sizeof(std::atomic<uint8_t>) + handle_bytes) * 8u;
    if (axiom::TRLMap::MemoryOptimalBitSpacePower(
            partial_crossover - 1, partial_k) != partial_bsp ||
        axiom::TRLMap::MemoryOptimalBitSpacePower(
            partial_crossover, partial_k) != partial_bsp + 1) {
        std::cerr << "unused segment padding acquired a handle charge\n";
        return 1;
    }

    // The structural floor remains representable for tiny/low-K maps.
    if (axiom::TRLMap::MemoryOptimalBitSpacePower(
            1, axiom::kTrlSlotsPerChunkLog2) !=
            axiom::kTrlSlotsPerChunkLog2 ||
        axiom::TRLMap::MemoryOptimalBitSpacePower(0, 37) !=
            axiom::kTrlSlotsPerChunkLog2) {
        std::cerr << "small-map structural floor changed\n";
        return 1;
    }

    // Minimize the SAME byte objective over the reachable interval. Capping
    // quotient width must not lower the caller's K or assume convex costs at
    // the chunk-segment allocation boundary.
    for (uint64_t n : {uint64_t{1}, uint64_t{4096}, uint64_t{101372}, uint64_t{4'000'000}}) {
        for (uint32_t k : {23u, 26u, 37u, 64u}) {
            for (uint32_t cap : {10u, 18u, 21u, 22u, 24u}) {
                uint64_t best_cost = UINT64_MAX;
                uint32_t expected = axiom::kTrlSlotsPerChunkLog2;
                const uint32_t min_q = std::max(
                    axiom::kTrlSlotsPerChunkLog2, k > 56u ? k - 56u : 0u);
                const uint32_t max_q = std::min(
                    std::max(cap, axiom::kTrlSlotsPerChunkLog2), k - 1u);
                for (uint32_t q = min_q; q <= max_q; ++q) {
                    const uint64_t chunks = uint64_t{1} <<
                        (q - axiom::kTrlSlotsPerChunkLog2);
                    const uint64_t allocated = ((chunks + 4095) / 4096) * 4096;
                    const uint64_t cost = n * (k - q) +
                        allocated * sizeof(axiom::Chunk) * 8 + chunks * 8 +
                        std::min(n, chunks) * handle_bytes * 8;
                    if (cost <= best_cost) { best_cost = cost; expected = q; }
                }
                if (axiom::TRLMap::MemoryOptimalBitSpacePower(n, k, cap) != expected) {
                    std::cerr << "reachable geometry is not the restricted minimum\n";
                    return 1;
                }
            }
        }
    }

    std::cout << "TRLMap resident-byte geometry test passed\n";
    return 0;
}
