#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace axiom::detail {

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
