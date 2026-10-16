#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace axiom::detail {

struct PackedRouteRunOrder {
    unsigned index_bits;
    uint32_t index_mask;
    bool encoded;

    uint32_t Index(uint32_t word) const {
        return encoded ? word & index_mask : word;
    }
};

// Sort by (promoted prefix, original run position) using the caller's existing
// four-byte/index workspace. Usually both fields fit in one uint32_t, so each
// packed routing prefix is decoded exactly once instead of in every comparison.
// Oversized runs retain the original comparator; no wider scratch is allocated.
template <class Prefix>
inline PackedRouteRunOrder SortPackedRouteRunIndices(
    uint32_t* order, uint32_t count, unsigned prefix_bits, Prefix prefix) {
    unsigned index_bits = 0;
    while ((UINT64_C(1) << index_bits) < count) ++index_bits;
    const uint32_t index_mask = static_cast<uint32_t>(
        (UINT64_C(1) << index_bits) - 1u);
    // prefix_bits is positive for a widening split; explicitly handle zero
    // without a shift by 32 for the general helper's all-equal-prefix case.
    const bool encoded = prefix_bits != 0 && prefix_bits <= 32u - index_bits;
    const PackedRouteRunOrder layout{index_bits, index_mask, encoded};
    if (count == 0) return layout;
    if (encoded) {
        for (uint32_t i = 0; i < count; ++i)
            order[i] = (static_cast<uint32_t>(prefix(i)) << index_bits) | i;
        std::sort(order, order + count);
    } else {
        for (uint32_t i = 0; i < count; ++i) order[i] = i;
        std::sort(order, order + count, [&](uint32_t a, uint32_t b) {
            const uint64_t pa = prefix(a), pb = prefix(b);
            return pa == pb ? a < b : pa < pb;
        });
    }
    return layout;
}

// Packed routing fields are little-endian bit streams, not aligned machine
// words. Touch exactly the bytes occupied by the field, including a possible
// ninth byte for an unaligned 64-bit field. No padding/overread is required.
inline uint64_t LoadPackedRouteBits(const uint8_t* data, size_t offset,
                                    uint32_t width) {
    if (width == 0) return 0;
    const size_t byte = offset >> 3u;
    const unsigned shift = static_cast<unsigned>(offset & 7u);
    const unsigned bytes = (shift + width + 7u) >> 3u;
    uint64_t result = static_cast<uint64_t>(data[byte]) >> shift;
    for (unsigned i = 1; i < bytes; ++i)
        result |= static_cast<uint64_t>(data[byte + i]) << (8u * i - shift);
    return width == 64 ? result : result & ((UINT64_C(1) << width) - 1u);
}

inline void StorePackedRouteBits(uint8_t* data, size_t offset,
                                  uint64_t value, uint32_t width) {
    if (width == 0) return;
    size_t byte = offset >> 3u;
    unsigned shift = static_cast<unsigned>(offset & 7u);
    unsigned done = 0;
    while (done < width) {
        const unsigned take = std::min(8u - shift, width - done);
        const unsigned mask = ((1u << take) - 1u) << shift;
        data[byte] = static_cast<uint8_t>(
            (data[byte] & ~mask) | (((value >> done) << shift) & mask));
        done += take;
        ++byte;
        shift = 0;
    }
}

// Bounded word access for run-span copying. Constant-size memcpy operations
// avoid alignment/aliasing assumptions and byte-at-a-time loops. The existing
// portable field helpers remain the fallback on non-little-endian platforms.
inline uint64_t LoadPackedRouteWord(const uint8_t* data, size_t offset,
                                     uint32_t width) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (width == 0) return 0;
    const uint8_t* at = data + (offset >> 3u);
    const unsigned shift = static_cast<unsigned>(offset & 7u);
    const unsigned bytes = (shift + width + 7u) >> 3u;
    uint64_t word = 0;
    if (bytes >= 8) {
        std::memcpy(&word, at, sizeof(word));
    } else {
        unsigned remaining = bytes;
        unsigned copied = 0;
        if (remaining >= 4) {
            uint32_t part;
            std::memcpy(&part, at, sizeof(part));
            word = part;
            copied = 4;
            remaining -= 4;
        }
        if (remaining >= 2) {
            uint16_t part;
            std::memcpy(&part, at + copied, sizeof(part));
            word |= static_cast<uint64_t>(part) << (8u * copied);
            copied += 2;
            remaining -= 2;
        }
        if (remaining != 0)
            word |= static_cast<uint64_t>(at[copied]) << (8u * copied);
    }
    word >>= shift;
    // Nine bytes imply a nonzero shift; neither branch shifts by64.
    if (bytes == 9) word |= static_cast<uint64_t>(at[8]) << (64u - shift);
    return width == 64 ? word : word & ((UINT64_C(1) << width) - 1u);
#else
    return LoadPackedRouteBits(data, offset, width);
#endif
}

inline void StorePackedRouteWord(uint8_t* data, size_t offset,
                                  uint64_t value, uint32_t width) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (width == 0) return;
    uint8_t* at = data + (offset >> 3u);
    const unsigned shift = static_cast<unsigned>(offset & 7u);
    if (shift != 0) {
        const uint32_t take = std::min<uint32_t>(8u - shift, width);
        const uint32_t mask = ((1u << take) - 1u) << shift;
        *at = static_cast<uint8_t>((*at & ~mask) | ((value << shift) & mask));
        if (take == width) return;
        value >>= take;
        width -= take;
        ++at;
    }
    if (width == 64) {
        std::memcpy(at, &value, sizeof(value));
        return;
    }
    if (width >= 32) {
        const uint32_t part = static_cast<uint32_t>(value);
        std::memcpy(at, &part, sizeof(part));
        at += 4;
        value >>= 32u;
        width -= 32u;
    }
    if (width >= 16) {
        const uint16_t part = static_cast<uint16_t>(value);
        std::memcpy(at, &part, sizeof(part));
        at += 2;
        value >>= 16u;
        width -= 16u;
    }
    if (width >= 8) {
        *at++ = static_cast<uint8_t>(value);
        value >>= 8u;
        width -= 8u;
    }
    if (width != 0) {
        const uint32_t mask = (1u << width) - 1u;
        *at = static_cast<uint8_t>((*at & ~mask) | (value & mask));
    }
#else
    StorePackedRouteBits(data, offset, value, width);
#endif
}

// Build once per packed geometry, not once per short unchanged run span.
// Unsupported wide entries retain the caller's existing scalar fallback.
struct PackedRouteRunCopyLayout {
    uint32_t bits_per_entry;
    uint32_t entries_per_word;
    uint64_t runend_mask = 0;

    explicit PackedRouteRunCopyLayout(uint32_t bpe)
        : bits_per_entry(bpe),
          entries_per_word(bpe == 0 || bpe > 64 ? 0 : 64u / bpe) {
        for (uint32_t entry = 0; entry < entries_per_word; ++entry)
            runend_mask |= UINT64_C(1) << (entry * bpe);
    }
    bool supported() const { return entries_per_word != 0; }
};

struct PackedRouteRunSpan {
    uint32_t entries = 0;
    uint32_t runends = 0;
};

// Return the entry immediately after the requested continuation bit, or the
// valid extent on underrun. The caller supplies its existing periodic masks:
// bit zero of each entry is a continuation, including entries wider than a
// machine word. Retain the word rank and select within the last word instead
// of recounting the packed prefix entry by entry. No padding or scratch exists.
//
// Every route probe runs this over half a chunk on average, once per level.
// Whole words are loaded inline and the periodic mask index advances by
// wrapping: a per-word modulo compiled to a 64-bit divide, and the per-word
// call to LoadPackedRouteWord, dominated the probe (profile 2026-10-15). Only
// the final partial word uses the bounded loader, so no byte past the valid
// extent is read.
inline uint32_t FindPackedRouteRunEnd(
    const uint8_t* data, uint32_t entries, uint32_t bits_per_entry,
    uint32_t requested_runends, const uint64_t* masks, size_t mask_count) {
    if (requested_runends == 0 || entries == 0) return 0;
    if (bits_per_entry == 0 || mask_count == 0) return entries;
    const size_t total_bits = static_cast<size_t>(entries) * bits_per_entry;
    const size_t full_words = total_bits / 64;
    uint32_t remaining = requested_runends;
    size_t mask = 0;
    const auto select = [&](uint64_t ends, size_t word) {
        while (remaining > 1) { ends &= ends - 1u; --remaining; }
        return static_cast<uint32_t>((word * 64 + __builtin_ctzll(ends)) / bits_per_entry + 1u);
    };
    for (size_t word = 0; word < full_words; ++word) {
        uint64_t bits;
        std::memcpy(&bits, data + word * 8, sizeof(bits));
        const uint64_t ends = bits & masks[mask];
        if (++mask == mask_count) mask = 0;
        const auto found = static_cast<uint32_t>(__builtin_popcountll(ends));
        if (found < remaining) {
            remaining -= found;
            continue;
        }
        return select(ends, word);
    }
    const auto tail = static_cast<uint32_t>(total_bits - full_words * 64);
    if (tail != 0) {
        const uint64_t ends = LoadPackedRouteWord(data, full_words * 64, tail) & masks[mask];
        if (static_cast<uint32_t>(__builtin_popcountll(ends)) >= remaining)
            return select(ends, full_words);
    }
    return entries;
}

// Same result as FindPackedRouteRunEnd, scanning from whichever end of the
// chunk is nearer. A chunk holds exactly one run (one set continuation bit)
// per occupied slot, so the caller's bitmap popcount `total_runends` locates
// run end r as the (total - r + 1)-th continuation bit counted from the last
// entry. This halves the average words scanned (a quarter of the chunk
// instead of half); the backward walk reads only words inside the valid
// extent, and an underrun (counts disagreeing) falls back to the forward scan.
inline uint32_t FindPackedRouteRunEndNearest(
    const uint8_t* data, uint32_t entries, uint32_t bits_per_entry,
    uint32_t requested_runends, uint32_t total_runends, const uint64_t* masks,
    size_t mask_count) {
    if (requested_runends == 0 || entries == 0) return 0;
    if (bits_per_entry == 0 || mask_count == 0) return entries;
    if (requested_runends >= total_runends ||
        static_cast<uint64_t>(requested_runends) * 2 <= total_runends)
        return FindPackedRouteRunEnd(data, entries, bits_per_entry, requested_runends,
                                     masks, mask_count);
    const size_t total_bits = static_cast<size_t>(entries) * bits_per_entry;
    const size_t full_words = total_bits / 64;
    const auto tail = static_cast<uint32_t>(total_bits - full_words * 64);
    size_t word = tail != 0 ? full_words : full_words - 1;
    size_t mask = word % mask_count;
    uint32_t remaining = total_runends - requested_runends + 1;
    for (;;) {
        uint64_t bits;
        if (word == full_words) bits = LoadPackedRouteWord(data, word * 64, tail);
        else std::memcpy(&bits, data + word * 8, sizeof(bits));
        uint64_t ends = bits & masks[mask];
        const auto found = static_cast<uint32_t>(__builtin_popcountll(ends));
        if (found >= remaining) {
            while (remaining > 1) {
                ends &= ~(UINT64_C(1) << (63 - __builtin_clzll(ends)));
                --remaining;
            }
            return static_cast<uint32_t>(
                (word * 64 + 63 - __builtin_clzll(ends)) / bits_per_entry + 1u);
        }
        remaining -= found;
        if (word == 0) break;
        --word;
        mask = mask == 0 ? mask_count - 1 : mask - 1;
    }
    return FindPackedRouteRunEnd(data, entries, bits_per_entry, requested_runends,
                                 masks, mask_count);
}

// Copy through exactly the requested runend using the same loaded word for
// run discovery and output. The valid source extent is available_entries,
// not a padded machine word. Bits outside the copied destination span survive.
// Buffers must be disjoint, or overlap only leftwards (dst <= src). Loading a
// complete source word before its write makes the latter overlap safe. An
// identical span still counts runends, but performs no writes. On underrun,
// return the copied valid extent and observed runends; callers retain their
// existing conservation/error checks. Unsupported widths touch no storage.
inline PackedRouteRunSpan CopyPackedRouteRuns(
    uint8_t* dst, size_t dst_bit, const uint8_t* src, size_t src_bit,
    uint32_t available_entries, uint32_t requested_runends,
    const PackedRouteRunCopyLayout& layout) {
    PackedRouteRunSpan result;
    if (requested_runends == 0 || available_entries == 0 || !layout.supported())
        return result;
    const bool same_span = dst == src && dst_bit == src_bit;
    while (result.entries < available_entries && result.runends < requested_runends) {
        uint32_t entries = std::min(layout.entries_per_word,
            available_entries - result.entries);
        uint32_t bits = entries * layout.bits_per_entry;
        const uint64_t packed = LoadPackedRouteWord(src, src_bit, bits);
        uint64_t runends = packed & layout.runend_mask;
        const uint32_t found = static_cast<uint32_t>(__builtin_popcountll(runends));
        const uint32_t wanted = requested_runends - result.runends;
        if (found >= wanted) {
            // Only the last word in a span needs selection. There are at most
            // floor(64/bpe) candidates; no table or item-sized scratch exists.
            for (uint32_t remaining = wanted; remaining > 1; --remaining)
                runends &= runends - 1u;
            const uint32_t last_bit = static_cast<uint32_t>(__builtin_ctzll(runends));
            entries = last_bit / layout.bits_per_entry + 1u;
            bits = entries * layout.bits_per_entry;
            result.runends += wanted;
        } else {
            result.runends += found;
        }
        if (!same_span) StorePackedRouteWord(dst, dst_bit, packed, bits);
        result.entries += entries;
        src_bit += bits;
        dst_bit += bits;
    }
    return result;
}

// Width-only migration preserves run order and continuation bits. Increasing
// the field adds zero headroom, not invented fingerprint bits; decreasing it
// keeps the most significant bits of each value's valid, right-aligned prefix.
inline void RepackRouteEntryWidths(const uint8_t* src, uint8_t* dst, uint32_t count,
                                  uint8_t old_la, uint8_t new_la,
                                  uint8_t old_vb, uint8_t new_vb,
                                  const uint8_t* value_widths) {
    const uint32_t old_bpe = 1u + old_la + old_vb;
    const uint32_t new_bpe = 1u + new_la + new_vb;
    const uint64_t la_mask = (UINT64_C(1) << old_la) - 1u;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t from = static_cast<size_t>(i) * old_bpe;
        const uint64_t packed = old_bpe <= 64
            ? LoadPackedRouteBits(src, from, old_bpe) : 0;
        const uint64_t cont = old_bpe <= 64 ? packed & 1u
            : LoadPackedRouteBits(src, from, 1);
        uint64_t la = old_bpe <= 64 ? (packed >> 1u) & la_mask
            : LoadPackedRouteBits(src, from + 1u, old_la);
        const uint64_t value = old_vb == 0 ? 0 : old_bpe <= 64
            ? packed >> (1u + old_la)
            : LoadPackedRouteBits(src, from + 1u + old_la, old_vb);
        if (new_la < old_la && value_widths[value] > new_la)
            la >>= value_widths[value] - new_la;
        const size_t to = static_cast<size_t>(i) * new_bpe;
        if (new_bpe <= 64) {
            StorePackedRouteBits(dst, to,
                cont | (la << 1u) | (value << (1u + new_la)), new_bpe);
        } else {
            StorePackedRouteBits(dst, to, cont, 1);
            StorePackedRouteBits(dst, to + 1u, la, new_la);
            StorePackedRouteBits(dst, to + 1u + new_la, value, new_vb);
        }
    }
}

}  // namespace axiom::detail
