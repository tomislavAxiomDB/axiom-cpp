#include "varint.h"

namespace axiom {

size_t EncodeVarint(uint8_t* buf, size_t bufSize, uint32_t value) {
    // Calculate required size first
    size_t size = VarintSize(value);
    if (size > bufSize) {
        return 0; // Buffer too small
    }
    
    // Encode MSB first: start from the most significant byte
    size_t pos = 0;
    uint32_t temp = value;
    
    // Calculate shift amounts for each byte position
    // For size N, we need shifts: 7*(N-1), 7*(N-2), ..., 7, 0
    for (size_t i = size - 1; i > 0; --i) {
        size_t shift = 7 * i;
        buf[pos++] = static_cast<uint8_t>((temp >> shift) & 0x7F) | 0x80;
    }
    
    // Last byte (no continuation bit)
    buf[pos++] = static_cast<uint8_t>(temp & 0x7F);
    
    return pos;
}

std::pair<uint32_t, size_t> DecodeVarint(const uint8_t* buf, size_t bufSize) {
    if (bufSize == 0) {
        return {0, 0}; // Underflow
    }

    // Handle 1-byte case efficiently
    if (buf[0] < 128) {
        return {static_cast<uint32_t>(buf[0]), 1};
    }

    // Determine size by counting continuation bits (MSB-first)
    size_t size = 1;
    for (size_t i = 0; i < bufSize && i < VARINT_MAX_BYTES; ++i) {
        if (buf[i] < 128) {
            size = i + 1;
            break;
        }
    }
    
    if (size > bufSize) {
        return {0, 0}; // Underflow
    }
    if (size > VARINT_MAX_BYTES) {
        return {0, 0}; // Overflow
    }

    // Decode MSB-first: first byte is shifted by 7*(size-1), second by 7*(size-2), etc.
    uint32_t value = 0;
    for (size_t i = 0; i < size; ++i) {
        size_t shift = 7 * (size - 1 - i);
        if (i < size - 1) {
            // Continuation byte
            value |= static_cast<uint32_t>(buf[i] & 0x7F) << shift;
        } else {
            // Last byte (no continuation bit)
            value |= static_cast<uint32_t>(buf[i]) << shift;
        }
    }
    
    return {value, size};
}

size_t VarintSize(uint32_t value) {
    size_t size = 1; // At least 1 byte
    while (value >= 128) {
        value >>= 7;
        size++;
    }
    return size;
}

std::vector<uint8_t> EncodeVarintToBytes(uint32_t value) {
    std::vector<uint8_t> result;
    size_t size = VarintSize(value);
    result.resize(size);
    size_t written = EncodeVarint(result.data(), result.size(), value);
    if (written == 0) {
        result.clear(); // Return empty vector on error
    }
    return result;
}

} // namespace axiom

