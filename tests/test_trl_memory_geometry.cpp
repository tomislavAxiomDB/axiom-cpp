#include "trl_map.h"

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

    // Settled 1B Workload-A populations. These are deliberately physical
    // routes: distinct hashes govern K, while every physical route consumes
    // packed memory and therefore governs the bsp/la byte exchange.
    constexpr std::array<Case, 4> cases{{
        {40'399'724, 35, 26},
        {244'647'627, 35, 28},
        {822'771'840, 35, 30},
        {40'407'725, 35, 26},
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

    // The structural floor remains representable for tiny/low-K maps.
    if (axiom::TRLMap::MemoryOptimalBitSpacePower(1, 8) != 10) {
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
                uint32_t expected = 10;
                for (uint32_t q = 10; q <= std::min(cap, k - 1); ++q) {
                    const uint64_t chunks = uint64_t{1} << (q - 10);
                    const uint64_t allocated = ((chunks + 4095) / 4096) * 4096;
                    const uint64_t cost = n * (k - q) + allocated * sizeof(axiom::Chunk) * 8 + chunks * 8;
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
