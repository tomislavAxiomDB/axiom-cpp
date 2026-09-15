#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace axiom::detail {

// Read exactly the bytes occupied by a little-endian packed field. No padding
// or word-alignment assumption: a 64-bit unaligned field can occupy nine bytes.
inline uint64_t ReadPackedField(const uint8_t* data, size_t bit_offset,
                                unsigned bit_count) {
    assert(bit_count <= 64);
    if (bit_count == 0) return 0;
    size_t byte = bit_offset / 8;
    const unsigned offset = static_cast<unsigned>(bit_offset & 7u);
    const unsigned head = std::min(bit_count, 8u - offset);
    uint64_t value = (data[byte++] >> offset) & ((1u << head) - 1u);
    bit_count -= head;
    unsigned filled = head;
    while (bit_count >= 8) {
        value |= uint64_t{data[byte++]} << filled;
        filled += 8;
        bit_count -= 8;
    }
    if (bit_count != 0)
        value |= uint64_t{data[byte] & ((1u << bit_count) - 1u)} << filled;
    return value;
}

// An arbitrary field update, not an append: preserve both neighboring spans,
// including high bits in the final byte. Interior bytes need only one store.
inline void WritePackedField(uint8_t* data, size_t bit_offset,
                             uint64_t value, unsigned bit_count) {
    assert(bit_count <= 64);
    if (bit_count == 0) return;
    size_t byte = bit_offset / 8;
    const unsigned offset = static_cast<unsigned>(bit_offset & 7u);
    if (offset != 0) {
        const unsigned head = std::min(bit_count, 8u - offset);
        const unsigned mask = ((1u << head) - 1u) << offset;
        data[byte] = static_cast<uint8_t>(
            (data[byte] & ~mask) | ((value << offset) & mask));
        ++byte;
        value >>= head;  // head <= 7
        bit_count -= head;
    }
    while (bit_count >= 8) {
        data[byte++] = static_cast<uint8_t>(value);
        value >>= 8;
        bit_count -= 8;
    }
    if (bit_count != 0) {
        const unsigned mask = (1u << bit_count) - 1u;
        data[byte] = static_cast<uint8_t>(
            (data[byte] & ~mask) | (value & mask));
    }
}

}  // namespace axiom::detail
