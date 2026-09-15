#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace axiom::detail {

// Append to a private packed stream, not an arbitrary bit-field update.
// [0, bit_offset) is already initialized; everything from bit_offset onward
// is disposable. Preserve the written prefix, initialize new bytes with
// stores (never read fresh destination bytes), and zero unused high bits in
// the final byte. No access past ceil((bit_offset + bit_count) / 8).
//
// In particular, a read/modify/write on a fresh anonymous page first maps the
// shared zero page, then faults again to replace it on write. Parallel TRL
// rebuilds paid for both faults, PTE locks, and COW TLB invalidations. Writing
// each fresh byte directly avoids that work without prefaulting allocation
// slack, an extra memset pass, or any additional resident/transient storage.
inline void AppendPackedValue(uint8_t* dst, size_t bit_offset,
                              uint64_t value, unsigned bit_count) {
    assert(bit_count <= 64);
    if (bit_count == 0) return;
    size_t byte = bit_offset / 8;
    const unsigned offset = static_cast<unsigned>(bit_offset & 7u);
    if (offset != 0) {
        const unsigned head = std::min(bit_count, 8u - offset);
        const unsigned mask = (1u << head) - 1u;
        dst[byte] = static_cast<uint8_t>(
            (dst[byte] & ((1u << offset) - 1u)) |
            ((value & mask) << offset));
        ++byte;
        value >>= head;  // head <= 7
        bit_count -= head;
    }
    while (bit_count >= 8) {
        dst[byte++] = static_cast<uint8_t>(value);
        value >>= 8;
        bit_count -= 8;
    }
    if (bit_count != 0)
        dst[byte] = static_cast<uint8_t>(value & ((1u << bit_count) - 1u));
}

// Same append contract; source and destination spans MUST NOT overlap.
// Copy full destination bytes directly, reading only the source bytes that
// contain requested bits. Only the initialized leading partial byte needs
// a read/modify/write. This is deliberately not a replacement for a generic
// bit copy that promises to preserve the destination suffix.
inline void AppendPackedSpan(uint8_t* dst, size_t dst_bit,
                             const uint8_t* src, size_t src_bit,
                             size_t bit_count) {
    if (bit_count == 0) return;
    const unsigned dst_offset = static_cast<unsigned>(dst_bit & 7u);
    if (dst_offset != 0) {
        const unsigned head = static_cast<unsigned>(
            std::min(bit_count, size_t{8u - dst_offset}));
        const unsigned src_offset = static_cast<unsigned>(src_bit & 7u);
        unsigned value = src[src_bit / 8] >> src_offset;
        if (src_offset + head > 8)
            value |= static_cast<unsigned>(src[src_bit / 8 + 1])
                     << (8u - src_offset);
        AppendPackedValue(dst, dst_bit, value, head);
        dst_bit += head;
        src_bit += head;
        bit_count -= head;
        if (bit_count == 0) return;
    }

    uint8_t* out = dst + dst_bit / 8;
    const uint8_t* in = src + src_bit / 8;
    const unsigned offset = static_cast<unsigned>(src_bit & 7u);
    const size_t bytes = bit_count / 8;
    if (offset == 0) {
        if (bytes != 0) std::memcpy(out, in, bytes);
    } else {
        for (size_t i = 0; i < bytes; ++i) {
            out[i] = static_cast<uint8_t>(
                (static_cast<unsigned>(in[i]) >> offset) |
                (static_cast<unsigned>(in[i + 1]) << (8u - offset)));
        }
    }
    const unsigned tail = static_cast<unsigned>(bit_count & 7u);
    if (tail != 0) {
        unsigned value = in[bytes] >> offset;
        if (offset + tail > 8)
            value |= static_cast<unsigned>(in[bytes + 1]) << (8u - offset);
        out[bytes] = static_cast<uint8_t>(value & ((1u << tail) - 1u));
    }
}

}  // namespace axiom::detail
