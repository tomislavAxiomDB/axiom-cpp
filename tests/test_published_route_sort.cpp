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

bool Check(size_t n, size_t width, unsigned pattern, bool small_leaves,
           unsigned known_prefix_bits = 0) {
    constexpr uint64_t kGuard = UINT64_C(0xfeedface98765432);
    constexpr uint8_t kMaskGuard = 0xe7;
    std::vector<uint64_t> hashes(n + 2, kGuard);
    std::vector<uint8_t> masks(n * width + 2, kMaskGuard);
    std::vector<Record> expected(n), actual(n);
    std::mt19937_64 random(1234567 + n * 31 + pattern);
    const uint64_t prefix_mask = known_prefix_bits == 0 ? UINT64_C(0) :
        (known_prefix_bits == 64 ? UINT64_MAX :
         UINT64_MAX << (64 - known_prefix_bits));
    constexpr uint64_t kSharedPrefix = UINT64_C(0x91a2b3c4d5e6f780);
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
        hash = (hash & ~prefix_mask) | (kSharedPrefix & prefix_mask);
        hashes[i + 1] = hash;
        expected[i].hash = hash;
        for (size_t b = 0; b < width; ++b) {
            const uint8_t byte = static_cast<uint8_t>(random());
            masks[1 + i * width + b] = byte;
            expected[i].mask[b] = byte;
        }
    }
    // The skipped passes encounter only one nonempty bucket, so their removal
    // should preserve even the previous tie permutation (beyond the required
    // coupled multiset invariant). Keep this reference allocation test-only.
    auto unskipped_hashes = hashes;
    auto unskipped_masks = masks;
    axiom::detail::SortPublishedRecordsInPlace(
        unskipped_hashes.data() + 1,
        width == 0 ? nullptr : unskipped_masks.data() + 1,
        n, width, small_leaves);
    axiom::detail::SortPublishedRecordsInPlace(
        hashes.data() + 1, width == 0 ? nullptr : masks.data() + 1,
        n, width, small_leaves, known_prefix_bits);
    if (hashes.front() != kGuard || hashes.back() != kGuard ||
        masks.front() != kMaskGuard || masks.back() != kMaskGuard ||
        !std::is_sorted(hashes.begin() + 1, hashes.end() - 1)) {
        std::cerr << "sort order or guard failure\n";
        return false;
    }
    if (hashes != unskipped_hashes || masks != unskipped_masks) {
        std::cerr << "prefix skip changed the unskipped coupled ordering\n";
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

bool CheckPartition(size_t n, size_t width, unsigned prefix, unsigned child_bits,
                    bool skewed) {
    constexpr uint64_t kGuard = UINT64_C(0xfeedface98765432);
    std::vector<uint64_t> hashes(n + 2, kGuard);
    std::vector<uint8_t> masks(n * width + 2, 0xe7);
    std::vector<Record> before(n), after(n);
    std::mt19937_64 rng(8134 + n + prefix);
    for (size_t i = 0; i < n; ++i) {
        const uint64_t hash = skewed ? UINT64_C(19) : rng() >> prefix;
        before[i].hash = hashes[i + 1] = hash;
        for (size_t b = 0; b < width; ++b)
            before[i].mask[b] = masks[1 + i * width + b] = static_cast<uint8_t>(rng());
    }
    const auto boundaries = axiom::detail::PartitionPublishedRecordsInPlace(
        hashes.data() + 1, width ? masks.data() + 1 : nullptr, n, width, prefix, child_bits);
    const size_t lanes = size_t{1} << child_bits;
    if (boundaries[0] != 0 || boundaries[lanes] != n) return false;
    for (size_t lane = 0; lane < lanes; ++lane) {
        if (boundaries[lane] > boundaries[lane + 1]) return false;
        for (size_t i = boundaries[lane]; i < boundaries[lane + 1]; ++i) {
            if (((hashes[i + 1] >> (64 - prefix - child_bits)) & (lanes - 1)) != lane)
                return false;
        }
        axiom::detail::SortPublishedRecordsInPlace(
            hashes.data() + 1 + boundaries[lane],
            width ? masks.data() + 1 + boundaries[lane] * width : nullptr,
            boundaries[lane + 1] - boundaries[lane], width, true,
            prefix + child_bits);
    }
    if (hashes.front() != kGuard || hashes.back() != kGuard ||
        masks.front() != 0xe7 || masks.back() != 0xe7 ||
        !std::is_sorted(hashes.begin() + 1, hashes.end() - 1)) return false;
    for (size_t i = 0; i < n; ++i) {
        after[i].hash = hashes[i + 1];
        for (size_t b = 0; b < width; ++b)
            after[i].mask[b] = masks[1 + i * width + b];
    }
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    return before == after;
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
    size_t prefix_cases = 0;
    for (bool small_leaves : {false, true})
        for (unsigned prefix = 0; prefix <= 64; ++prefix)
            for (size_t width : {0u, 1u, 2u, 8u, 9u})
                for (size_t n : {0u, 1u, 2u, 31u, 32u, 33u, 257u, 4096u})
                    for (unsigned pattern = 0; pattern < 7; ++pattern) {
                        if (!Check(n, width, pattern, small_leaves, prefix)) {
                            std::cerr << "prefix sort: n=" << n << " width=" << width
                                      << " pattern=" << pattern << " prefix=" << prefix
                                      << " small_leaves=" << small_leaves << '\n';
                            return 1;
                        }
                        ++prefix_cases;
                    }
    // Argument checks must also run on empty/singleton batches and before the
    // all-equal shortcut. Neither rejection may touch any caller-owned bytes.
    for (unsigned invalid_prefix : {65u, ~0u})
        for (size_t n : {0u, 1u, 2u})
            for (bool small_leaves : {false, true}) {
                std::array<uint64_t, 4> hashes{11, 9, 7, 5};
                std::array<uint8_t, 4> masks{0xe7, 0xa5, 0x5a, 0xe7};
                const auto before_hashes = hashes;
                const auto before_masks = masks;
                bool rejected = false;
                try {
                    axiom::detail::SortPublishedRecordsInPlace(
                        hashes.data() + 1, masks.data() + 1, n, 1,
                        small_leaves, invalid_prefix);
                } catch (const std::invalid_argument&) {
                    rejected = true;
                }
                if (!rejected || hashes != before_hashes || masks != before_masks)
                    return 1;
            }
    std::cout << "known-prefix route sort: " << prefix_cases
              << " cases passed, including every prefix width 0..64\n";
    size_t partition_cases = 0;
    for (size_t n : {0u, 1u, 33u, 8192u})
        for (size_t width : {0u, 1u, 9u})
            for (unsigned prefix : {0u, 1u, 6u, 7u, 8u, 11u, 16u, 55u, 56u, 63u})
                for (unsigned bits : {1u, 4u, 8u})
                    for (bool skewed : {false, true}) {
                        if (prefix + bits > 64) continue;
                        if (!CheckPartition(n, width, prefix, bits, skewed)) {
                            std::cerr << "partition lost order/provenance: n=" << n
                                      << " width=" << width << " prefix=" << prefix
                                      << " bits=" << bits << " skewed=" << skewed << '\n';
                            return 1;
                        }
                        ++partition_cases;
                    }
    bool rejected = false;
    try {
        axiom::detail::PartitionPublishedRecordsInPlace(nullptr, nullptr, 0, 0, 63, 2);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    if (!rejected) return 1;
    std::cout << "chunk-aligned route partition: " << partition_cases << " cases passed\n";
}
