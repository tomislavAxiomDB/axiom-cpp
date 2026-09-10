#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace axiom::detail {

// Unsigned byte-lexicographic prefix, padded with zeros. A differing prefix
// determines the exact order; a tie still requires suffix/length comparison.
// No alignment requirement and no access beyond the key's actual extent.
inline uint64_t KeyPrefix8(const uint8_t* key, size_t length) {
    if (length >= sizeof(uint64_t)) {
        uint64_t word;
        std::memcpy(&word, key, sizeof(word));
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        return __builtin_bswap64(word);
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        return word;
#else
#error Unsupported byte order
#endif
    }
    uint64_t prefix = 0;
    for (size_t i = 0; i < length; ++i)
        prefix |= uint64_t{key[i]} << (56u - 8u * i);
    return prefix;
}

inline int CompareKeyBytesAfterPrefix(
    uint64_t prefix_a, const uint8_t* a, size_t length_a,
    uint64_t prefix_b, const uint8_t* b, size_t length_b) {
    if (prefix_a != prefix_b) return prefix_a < prefix_b ? -1 : 1;
    const size_t common = std::min(length_a, length_b);
    if (common > sizeof(uint64_t)) {
        const int order = std::memcmp(a + sizeof(uint64_t), b + sizeof(uint64_t),
                                      common - sizeof(uint64_t));
        if (order != 0) return order;
    }
    return length_a < length_b ? -1 : (length_a > length_b ? 1 : 0);
}

inline int CompareKeyBytes(const uint8_t* a, size_t length_a,
                           const uint8_t* b, size_t length_b) {
    return CompareKeyBytesAfterPrefix(KeyPrefix8(a, length_a), a, length_a,
                                     KeyPrefix8(b, length_b), b, length_b);
}

// In-place MSD distribution of the EXISTING pointer-sized snapshot. Four
// bounded byte levels avoid an item-sized prefix/index/gather allocation.
// Small or nonseparating buckets use the exact comparison fallback;
// radix depth/workspace never grows with key length or record count. The
// fallback retains std::sort's existing logarithmic stack bound.
// key_of(record) returns a byte view with .data and .len members. Ordering is
// intentionally unstable, like the std::sort this replaces; equal keys retain
// all records and are resolved by the caller's existing sequence rules.
template <class RandomIt, class KeyOf>
void SortByteKeyRecords(RandomIt first, RandomIt last, const KeyOf& key_of,
                        size_t depth = 0) {
    if (first == last) return;
    const size_t count = static_cast<size_t>(last - first);
    if (count < 2) return;
    const auto comparison_sort = [&] {
        std::sort(first, last, [&](const auto& a, const auto& b) {
            const auto ka = key_of(a);
            const auto kb = key_of(b);
            return CompareKeyBytes(ka.data, ka.len, kb.data, kb.len) < 0;
        });
    };
    if (count < 64 || depth >= 4) {
        comparison_sort();
        return;
    }
    constexpr size_t kBuckets = 257;  // End-of-key sorts before byte zero.
    std::array<size_t, kBuckets> ends{};
    std::array<size_t, kBuckets> next{};
    const auto bucket_of = [&](const auto& record) {
        const auto key = key_of(record);
        return key.len <= depth ? size_t{0} : size_t{key.data[depth]} + 1;
    };
    // A bounded sample avoids even the first full histogram pass on common
    // prefixes. A missed split merely chooses the exact comparison sorter;
    // sample agreement is NEVER treated as proof that all keys are equal.
    const size_t first_bucket = bucket_of(*first);
    bool sampled_split = false;
    for (size_t sample = 1; sample < 8; ++sample)
        sampled_split = sampled_split ||
            bucket_of(*(first + (count / 8) * sample)) != first_bucket;
    if (!sampled_split) {
        comparison_sort();
        return;
    }
    for (auto it = first; it != last; ++it) ++ends[bucket_of(*it)];
    size_t offset = 0;
    size_t nonempty = 0;
    for (size_t bucket = 0; bucket < kBuckets; ++bucket) {
        nonempty += ends[bucket] != 0;
        next[bucket] = offset;
        offset += ends[bucket];
        ends[bucket] = offset;
    }
    if (nonempty == 1) {
        // Repeating a full scan at the next common-prefix byte buys nothing
        // here. Fall back immediately instead of making four useless passes.
        if (ends[0] != count) comparison_sort();
        return;
    }
    for (size_t bucket = 0; bucket < kBuckets; ++bucket) {
        while (next[bucket] < ends[bucket]) {
            const size_t target = bucket_of(*(first + next[bucket]));
            if (target == bucket) {
                ++next[bucket];
            } else {
                std::iter_swap(first + next[bucket], first + next[target]);
                ++next[target];
            }
        }
    }
    // Bucket zero consists solely of equal, ended keys.
    for (size_t bucket = 1; bucket < kBuckets; ++bucket)
        if (ends[bucket] - ends[bucket - 1] > 1)
            SortByteKeyRecords(first + ends[bucket - 1], first + ends[bucket],
                               key_of, depth + 1);
}

}  // namespace axiom::detail
