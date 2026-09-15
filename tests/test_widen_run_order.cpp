#include "widen_run_order.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <random>
#include <vector>

int main() {
    std::mt19937_64 rng(0x5125a11u);
    size_t cases = 0;
    size_t fallback_cases = 0;
    // Production widens by 1..12 bits. Larger fields exercise the exact
    // oversized-run fallback without requiring a million-entry fixture.
    for (unsigned bits = 1; bits < 32; ++bits) {
        const uint32_t prefix_mask = (uint32_t{1} << bits) - 1u;
        const uint32_t index_mask = (uint32_t{1} << (32u - bits)) - 1u;
        for (uint32_t count : {0u, 1u, 2u, 3u, 7u, 16u, 31u, 64u,
                               129u, 1024u, 4096u}) {
            for (unsigned pattern = 0; pattern < 5; ++pattern) {
                std::vector<uint32_t> prefixes(count);
                for (uint32_t i = 0; i < count; ++i) {
                    const uint64_t value = pattern == 0 ? rng() :
                        pattern == 1 ? i : pattern == 2 ? count - i :
                        pattern == 3 ? 7u : rng() % 3u;
                    prefixes[i] = static_cast<uint32_t>(value) & prefix_mask;
                }
                for (uint32_t start : {0u, 1789u, UINT32_MAX - count}) {
                    std::vector<uint32_t> expected(count);
                    std::iota(expected.begin(), expected.end(), start);
                    std::sort(expected.begin(), expected.end(),
                              [&](uint32_t a, uint32_t b) {
                        const auto pa = prefixes[a - start];
                        const auto pb = prefixes[b - start];
                        return pa != pb ? pa < pb : a < b;
                    });
                    for (bool packed : {false, true}) {
                        // Poison plus sentinels: the kernel initializes all
                        // scratch it uses and does not touch adjacent words.
                        std::vector<uint32_t> order(count + 2u, 0xdeadbeefu);
                        uint64_t decodes = 0;
                        axiom::detail::SortWidenedRunIndices(
                            order.data() + 1, start, count, bits,
                            [&](uint32_t index) {
                                ++decodes;
                                return prefixes.at(index - start);
                            }, packed);
                        if (order.front() != 0xdeadbeefu ||
                            order.back() != 0xdeadbeefu ||
                            !std::equal(expected.begin(), expected.end(),
                                        order.begin() + 1)) {
                            std::cerr << "widen order mismatch bits=" << bits
                                      << " count=" << count << '\n';
                            return 1;
                        }
                        if (packed && count > 1 && count - 1u <= index_mask &&
                            decodes != count) {
                            std::cerr << "packed ordering decoded a prefix twice\n";
                            return 1;
                        }
                        if (count < 2 && decodes != 0) return 1;
                        if (packed && count > 1 && count - 1u > index_mask)
                            ++fallback_cases;
                        ++cases;
                    }
                }
            }
        }
    }
    axiom::detail::SortWidenedRunIndices(
        nullptr, 0, 0, 1, [](uint32_t) { return uint64_t{0}; });
    std::cout << "widen run ordering: " << cases << " exact-order cases, "
              << fallback_cases << " oversized-run fallbacks passed; "
              << "unchanged uint32 scratch\n";
}
