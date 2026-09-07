#include "published_route_sort.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

namespace {
struct Record {
    uint64_t hash;
    std::array<uint8_t, 9> mask{};
    bool operator<(const Record& b) const {
        return hash < b.hash || (hash == b.hash && mask < b.mask);
    }
    bool operator==(const Record& b) const {
        return hash == b.hash && mask == b.mask;
    }
};

bool Check(size_t n, size_t width, unsigned pattern, bool small_leaves) {
    constexpr uint64_t kGuard = UINT64_C(0xfeedface98765432);
    constexpr uint8_t kMaskGuard = 0xe7;
    std::vector<uint64_t> hashes(n + 2, kGuard);
    std::vector<uint8_t> masks(n * width + 2, kMaskGuard);
    std::vector<Record> expected(n), actual(n);
    std::mt19937_64 random(1234567 + n * 31 + pattern);
    for (size_t i = 0; i < n; ++i) {
        uint64_t hash = random();
        switch (pattern) {
            case 1: hash = (hash >> 12) | UINT64_C(0x91a0000000000000); break;
            case 2: hash = UINT64_MAX - 17; break;
            case 3: hash = i; break;
            case 4: hash = n - i; break;
            case 5: hash &= 15; break;
            case 6: hash = (hash & 255) | UINT64_C(0xfedcba9876543200); break;
            default: break;
        }
        hashes[i + 1] = hash;
        expected[i].hash = hash;
        for (size_t b = 0; b < width; ++b) {
            const uint8_t byte = static_cast<uint8_t>(random());
            masks[1 + i * width + b] = byte;
            expected[i].mask[b] = byte;
        }
    }
    axiom::detail::SortPublishedRecordsInPlace(
        hashes.data() + 1, width == 0 ? nullptr : masks.data() + 1,
        n, width, small_leaves);
    if (hashes.front() != kGuard || hashes.back() != kGuard ||
        masks.front() != kMaskGuard || masks.back() != kMaskGuard ||
        !std::is_sorted(hashes.begin() + 1, hashes.end() - 1)) {
        std::cerr << "sort order or guard failure\n";
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        actual[i].hash = hashes[i + 1];
        for (size_t b = 0; b < width; ++b)
            actual[i].mask[b] = masks[1 + i * width + b];
    }
    // Only the hash order is specified for duplicates. Compare full coupled
    // multisets to catch any mask mismatch, lost duplicate, or deduplication.
    std::sort(expected.begin(), expected.end());
    std::sort(actual.begin(), actual.end());
    if (actual != expected) {
        std::cerr << "coupled provenance multiset changed\n";
        return false;
    }
    return true;
}
}  // namespace

int main() {
    // This accounting formula predates the leaf optimization and is unchanged.
    static_assert(axiom::detail::kPublishedRadixMaxFrames == 2041);
    static_assert(axiom::detail::kPublishedRadixFixedScratchBytes ==
                  2041 * sizeof(axiom::detail::PublishedRadixFrame) +
                  768 * sizeof(size_t));
    static_assert(axiom::detail::kPublishedSortLeafRecords == 32);
    size_t cases = 0;
    for (bool small_leaves : {false, true}) {
        axiom::detail::SortPublishedRecordsInPlace(
            nullptr, nullptr, 0, 0, small_leaves);
        for (size_t width : {0u, 1u, 2u, 8u, 9u}) {
            for (size_t n : {0u, 1u, 2u, 3u, 15u, 31u, 32u, 33u,
                             63u, 64u, 255u, 256u, 257u, 4096u, 65536u}) {
                for (unsigned pattern = 0; pattern < 7; ++pattern) {
                    if (!Check(n, width, pattern, small_leaves)) {
                        std::cerr << "n=" << n << " width=" << width
                                  << " pattern=" << pattern
                                  << " small_leaves=" << small_leaves << '\n';
                        return 1;
                    }
                    ++cases;
                }
            }
        }
    }
    std::cout << "published route sort: " << cases
              << " cases passed; fixed scratch bytes="
              << axiom::detail::kPublishedRadixFixedScratchBytes << '\n';
}
