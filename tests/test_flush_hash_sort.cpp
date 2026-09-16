#include "flush_hash_sort.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
constexpr uint64_t kGuard = UINT64_C(0x13579bdf2468ace0);

void Check(const std::vector<uint64_t>& input) {
    auto expected = input;
    std::stable_sort(expected.begin(), expected.end());
    std::vector<uint64_t> values(input.size() + 2, kGuard);
    std::vector<uint64_t> scratch(input.size() + 2, kGuard);
    std::copy(input.begin(), input.end(), values.begin() + 1);
    axiom::detail::SortFlushHashes(values.data() + 1, scratch.data() + 1,
                                   input.size());
    if (!std::equal(expected.begin(), expected.end(), values.begin() + 1))
        throw std::runtime_error("full-hash ordering differs from stable oracle");
    if (values.front() != kGuard || values.back() != kGuard ||
        scratch.front() != kGuard || scratch.back() != kGuard)
        throw std::runtime_error("sort exceeded a caller-owned span");
}
}  // namespace

int main() {
    axiom::detail::SortFlushHashes(nullptr, nullptr, 0);
    std::mt19937_64 rng(0xcac4e64);
    for (size_t count : {0u, 1u, 2u, 31u, 256u, 4096u, 65535u, 65536u,
                         65537u, 653504u, 1307008u}) {
        std::vector<uint64_t> values(count);
        for (auto& value : values) value = rng();
        Check(values);
        std::sort(values.begin(), values.end());
        Check(values);
        std::reverse(values.begin(), values.end());
        Check(values);
        std::fill(values.begin(), values.end(), 0);
        Check(values);
        std::fill(values.begin(), values.end(), UINT64_MAX);
        Check(values);
        for (size_t i = 0; i < count; ++i)
            values[i] = i % 2 ? UINT64_MAX : 0;
        Check(values);
    }
    // Every highest varying byte, both parities of the remaining byte passes,
    // exact common nonzero prefixes, and empty / singleton distribution bins.
    for (unsigned bytes = 1; bytes <= 8; ++bytes) {
        const uint64_t mask = bytes == 8 ? UINT64_MAX
            : (uint64_t{1} << (bytes * 8)) - 1;
        for (size_t count : {8193u, 65536u, 131073u}) {
            std::vector<uint64_t> values(count);
            for (auto& value : values) value = ~mask | (rng() & mask);
            Check(values);
            for (size_t i = 0; i < count; ++i) {
                // Nearly all records share their top byte; the remaining
                // bins include just one record or none. No sampling premise.
                const uint64_t low_mask = mask >> 8;
                values[i] = (~mask) | (i < 255
                    ? (uint64_t{i} << ((bytes - 1) * 8))
                    : (rng() & low_mask));
            }
            Check(values);
        }
    }
    std::cout << "PASS: full hash order, duplicates, prefixes, parity, skew, bounds\n";
}
