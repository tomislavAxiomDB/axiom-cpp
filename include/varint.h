#ifndef VARINT_H
#define VARINT_H

#include <cstdint>
#include <cstddef>
#include <utility>
#include <vector>

namespace axiom {

// Maximum number of bytes a varint can use for uint32_t
constexpr size_t VARINT_MAX_BYTES = 5;

// EncodeVarint encodes a uint32 value as a varint
// Returns the number of bytes written, or 0 on error
// buf must have at least VARINT_MAX_BYTES capacity
size_t EncodeVarint(uint8_t* buf, size_t bufSize, uint32_t value);

// DecodeVarint decodes a varint from a byte slice
// Returns the decoded value, number of bytes read, or (0, 0) on error
// bufSize is the size of the buffer
std::pair<uint32_t, size_t> DecodeVarint(const uint8_t* buf, size_t bufSize);

// VarintSize returns the number of bytes needed to encode a value (1-5 bytes for uint32_t)
size_t VarintSize(uint32_t value);

// EncodeVarintToBytes encodes a uint32 value as a varint and returns the bytes
// Returns an empty vector on error
std::vector<uint8_t> EncodeVarintToBytes(uint32_t value);

} // namespace axiom

#endif // VARINT_H

