#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace axiom::detail {

struct PublishedRadixFrame {
    size_t begin = 0;
    size_t end = 0;
    unsigned shift = 0;
};

// Unchanged fixed bound: at each of eight byte depths, at most 255 sibling
// ranges wait while one is descended. Neither path allocates item-sized scratch.
constexpr size_t kPublishedRadixMaxFrames = 1u + 8u * 255u;
constexpr uint64_t kPublishedRadixFixedScratchBytes =
    sizeof(PublishedRadixFrame) * kPublishedRadixMaxFrames +
    3u * 256u * sizeof(size_t);
constexpr size_t kPublishedSortLeafRecords = 32;

// Partition one complete high-hash domain into disjoint finer domains. This
// only permutes the caller's arrays: hashes keep every provenance byte, and
// no item-scaled scratch or second journal is created. Callers may process
// the resulting ranges concurrently only when each boundary is a chunk
// boundary at every physical level they mutate.
inline std::array<size_t, 257> PartitionPublishedRecordsInPlace(
    uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
    unsigned domain_bits, unsigned child_bits) {
    if (child_bits == 0 || child_bits > 8 || domain_bits > 64 - child_bits ||
        (n != 0 && (hashes == nullptr || (mask_bytes != 0 && masks == nullptr))))
        throw std::invalid_argument("invalid published route partition");
    const size_t buckets = size_t{1} << child_bits;
    const unsigned shift = 64 - domain_bits - child_bits;
    const uint64_t bucket_mask = buckets - 1;
    std::array<size_t, 256> counts{};
    std::array<size_t, 256> cursors{};
    std::array<size_t, 257> boundaries{};
    for (size_t i = 0; i < n; ++i)
        ++counts[(hashes[i] >> shift) & bucket_mask];
    for (size_t bucket = 0; bucket < buckets; ++bucket) {
        boundaries[bucket + 1] = boundaries[bucket] + counts[bucket];
        cursors[bucket] = boundaries[bucket];
    }
    if (boundaries[buckets] != n) std::abort();
    for (size_t bucket = 0; bucket < buckets; ++bucket) {
        while (cursors[bucket] < boundaries[bucket + 1]) {
            const size_t at = cursors[bucket];
            const size_t target = (hashes[at] >> shift) & bucket_mask;
            if (target == bucket) {
                ++cursors[bucket];
                continue;
            }
            if (cursors[target] >= boundaries[target + 1]) std::abort();
            const size_t to = cursors[target]++;
            std::swap(hashes[at], hashes[to]);
            for (size_t byte = 0; byte < mask_bytes; ++byte)
                std::swap(masks[at * mask_bytes + byte], masks[to * mask_bytes + byte]);
        }
    }
    return boundaries;
}

// Numeric hash order is chunk order at every TRL level. Every permutation must
// carry the complete provenance mask with its hash; duplicate hashes retain
// their exact multiset of masks (no stable ordering is required). The caller
// owns both arrays exclusively. This does not touch map geometry or routes.
// finish_small_leaves=false retains the former radix for same-binary A/B.
// known_prefix_bits is a caller-proven shared HIGH-hash prefix, not the number
// of bits used by the map. Only complete known bytes are skipped; a partial
// byte must still be ordered. Domain partitioning establishes this precondition
// without another full-array validation pass. The default proves no prefix.
inline void SortPublishedRecordsInPlaceFallback(
    uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
    bool finish_small_leaves, unsigned known_prefix_bits = 0) {
    if (known_prefix_bits > 64)
        throw std::invalid_argument("invalid published route sort prefix");
    // A complete known hash makes every record a tie. Preserve every coupled
    // mask in place, and avoid an unsigned shift underflow below.
    if (n < 2 || known_prefix_bits == 64) return;
    std::array<PublishedRadixFrame, kPublishedRadixMaxFrames> pending{};
    size_t pending_size = 1;
    pending[0] = PublishedRadixFrame{
        0, n, 56u - 8u * (known_prefix_bits / 8u)};
    std::array<size_t, 256> counts{};
    std::array<size_t, 256> begins{};
    std::array<size_t, 256> cursors{};

    auto swap_record = [&](size_t a, size_t b) {
        if (a == b) return;
        std::swap(hashes[a], hashes[b]);
        for (size_t byte = 0; byte < mask_bytes; ++byte) {
            std::swap(masks[a * mask_bytes + byte],
                      masks[b * mask_bytes + byte]);
        }
    };

    while (pending_size != 0) {
        const PublishedRadixFrame frame = pending[--pending_size];
        const size_t count = frame.end - frame.begin;
        if (count < 2) continue;
        if (finish_small_leaves && count <= kPublishedSortLeafRecords) {
            // Finishing a tiny leaf avoids clearing/scanning 256 counters at
            // each remaining radix depth. Adjacent coupled swaps require no
            // mask copy, auxiliary record array, or additional stack buffer.
            // The fixed cutoff bounds the quadratic work to at most 496 swaps.
            for (size_t i = frame.begin + 1; i < frame.end; ++i) {
                for (size_t j = i;
                     j > frame.begin && hashes[j] < hashes[j - 1]; --j) {
                    swap_record(j, j - 1);
                }
            }
            continue;
        }
        counts.fill(0);
        for (size_t i = frame.begin; i < frame.end; ++i)
            ++counts[(hashes[i] >> frame.shift) & 0xffu];

        size_t sum = frame.begin;
        for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
            begins[bucket] = sum;
            cursors[bucket] = sum;
            sum += counts[bucket];
        }
        if (sum != frame.end) std::abort();

        for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
            const size_t end = begins[bucket] + counts[bucket];
            while (cursors[bucket] < end) {
                const size_t at = cursors[bucket];
                const size_t target =
                    (hashes[at] >> frame.shift) & 0xffu;
                if (target == bucket) {
                    ++cursors[bucket];
                    continue;
                }
                if (cursors[target] >= begins[target] + counts[target])
                    std::abort();
                swap_record(at, cursors[target]++);
            }
        }

        if (frame.shift == 0) continue;
        const unsigned next_shift = frame.shift - 8;
        for (size_t bucket = counts.size(); bucket-- > 0;) {
            if (counts[bucket] < 2) continue;
            if (pending_size == pending.size()) std::abort();
            pending[pending_size++] = PublishedRadixFrame{
                begins[bucket], begins[bucket] + counts[bucket], next_shift};
        }
    }
}

// Test-only instantiations count writes to the caller's coupled arrays. The
// production specialization has no counter loads, branches, or increments.
// Local leaf sorting also moves records, but only inside its fixed L1-sized
// workspace; array_record_writes deliberately does not count those moves.
struct PublishedSortWork {
    uint64_t array_record_writes = 0;
    uint64_t leaf_comparisons = 0;
    uint64_t permutation_cycles = 0;
};

template <size_t MaskBytes, bool CountWork = false>
inline void SortPublishedRecordsByCycles(
    uint64_t* hashes, uint8_t* masks, size_t n, unsigned known_prefix_bits,
    PublishedSortWork* work = nullptr) {
    static_assert(MaskBytes <= 8);
    struct Record {
        uint64_t hash;
        std::array<uint8_t, MaskBytes> mask;
    };
    // Only seven depths can enqueue children: the last (shift zero) never
    // does. Thus 1 + 7*255 frames suffice even when every radix bucket is live.
    // Use the former spare eighth depth to fund bounded local leaf storage;
    // the advertised admission allowance remains exactly unchanged.
    constexpr size_t kFrames = 1u + 7u * 255u;
    static_assert(kFrames * sizeof(PublishedRadixFrame) +
                      3u * 256u * sizeof(size_t) +
                      kPublishedSortLeafRecords * sizeof(Record) +
                      sizeof(Record) + 4096u <=
                  kPublishedRadixFixedScratchBytes,
                  "cycle/leaf workspace must fit the original scratch bound");
    if (known_prefix_bits > 64)
        throw std::invalid_argument("invalid published route sort prefix");
    if (n < 2 || known_prefix_bits == 64) return;
    std::array<PublishedRadixFrame, kFrames> pending{};
    size_t pending_size = 1;
    pending[0] = {0, n, 56u - 8u * (known_prefix_bits / 8u)};
    std::array<size_t, 256> counts{};
    std::array<size_t, 256> begins{};
    std::array<size_t, 256> cursors{};
    std::array<Record, kPublishedSortLeafRecords> leaf;

    auto load = [&](size_t at) {
        Record record;
        record.hash = hashes[at];
        if constexpr (MaskBytes != 0)
            std::memcpy(record.mask.data(), masks + at * MaskBytes, MaskBytes);
        return record;
    };
    auto store = [&](size_t at, const Record& record) {
        hashes[at] = record.hash;
        if constexpr (MaskBytes != 0)
            std::memcpy(masks + at * MaskBytes, record.mask.data(), MaskBytes);
        if constexpr (CountWork) ++work->array_record_writes;
    };
    while (pending_size != 0) {
        const auto frame = pending[--pending_size];
        const size_t count = frame.end - frame.begin;
        if (count < 2) continue;
        if (count <= kPublishedSortLeafRecords) {
            // Avoid copying already-ordered or equal leaves. Random leaves
            // usually fail this check after the first few comparisons.
            if (std::is_sorted(hashes + frame.begin, hashes + frame.end))
                continue;
            for (size_t i = 0; i < count; ++i) leaf[i] = load(frame.begin + i);
            // O(m log m) comparisons in at most 32 local records, rather than
            // O(m^2) adjacent swaps across the caller's separate arrays. Equal
            // hashes retain their complete mask multiset, not a promised order.
            std::sort(leaf.begin(), leaf.begin() + count,
                [&](const Record& a, const Record& b) {
                    if constexpr (CountWork) ++work->leaf_comparisons;
                    return a.hash < b.hash;
                });
            for (size_t i = 0; i < count; ++i) store(frame.begin + i, leaf[i]);
            continue;
        }
        counts.fill(0);
        for (size_t i = frame.begin; i < frame.end; ++i)
            ++counts[(hashes[i] >> frame.shift) & 0xffu];
        size_t sum = frame.begin;
        for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
            begins[bucket] = cursors[bucket] = sum;
            sum += counts[bucket];
        }
        if (sum != frame.end) std::abort();

        for (size_t bucket = 0; bucket < counts.size(); ++bucket) {
            const size_t end = begins[bucket] + counts[bucket];
            while (cursors[bucket] < end) {
                const size_t at = cursors[bucket];
                if (((hashes[at] >> frame.shift) & 0xffu) == bucket) {
                    ++cursors[bucket];
                    continue;
                }
                // Leave the cycle's first hole untouched until its matching
                // record is found. Every other destination is written once,
                // without rewriting the hole after each two-record swap.
                Record carried = load(at);
                if constexpr (CountWork) ++work->permutation_cycles;
                for (;;) {
                    const size_t target = (carried.hash >> frame.shift) & 0xffu;
                    if (target == bucket) break;
                    if (cursors[target] >= begins[target] + counts[target])
                        std::abort();
                    const size_t to = cursors[target]++;
                    const Record displaced = load(to);
                    store(to, carried);
                    carried = displaced;
                }
                store(at, carried);
                ++cursors[bucket];
            }
        }
        if (frame.shift == 0) continue;
        for (size_t bucket = counts.size(); bucket-- > 0;) {
            if (counts[bucket] < 2) continue;
            if (pending_size == pending.size()) std::abort();
            pending[pending_size++] = {
                begins[bucket], begins[bucket] + counts[bucket], frame.shift - 8u};
        }
    }
}

// Common packed provenance widths use the bounded cycle/leaf path. Unusual
// widths and the existing explicit no-small-leaf diagnostic retain the former
// implementation. Neither path allocates item-scaled or shared scratch.
inline void SortPublishedRecordsInPlace(
    uint64_t* hashes, uint8_t* masks, size_t n, size_t mask_bytes,
    bool finish_small_leaves, unsigned known_prefix_bits = 0) {
    if (finish_small_leaves) {
        switch (mask_bytes) {
            case 0: return SortPublishedRecordsByCycles<0>(hashes, masks, n, known_prefix_bits);
            case 1: return SortPublishedRecordsByCycles<1>(hashes, masks, n, known_prefix_bits);
            case 2: return SortPublishedRecordsByCycles<2>(hashes, masks, n, known_prefix_bits);
            case 4: return SortPublishedRecordsByCycles<4>(hashes, masks, n, known_prefix_bits);
            case 8: return SortPublishedRecordsByCycles<8>(hashes, masks, n, known_prefix_bits);
            default: break;
        }
    }
    SortPublishedRecordsInPlaceFallback(
        hashes, masks, n, mask_bytes, finish_small_leaves, known_prefix_bits);
}

}  // namespace axiom::detail
