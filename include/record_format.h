#pragma once

#include "varint.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace axiom {

// The slot retains its 32-byte layout. Put's zero type bits preserve the old
// representation; comparison must always use RecordSequence, never the tag.
enum class RecordType : uint8_t { kPut = 0, kDelete = 1, kSingleDelete = 2, kMerge = 3 };
constexpr uint64_t kMaxRecordSequence = (uint64_t{1} << 56) - 1;
constexpr uint32_t kLegacyRecordFormat = 1;
constexpr uint32_t kTypedRecordFormat = 2;
inline uint64_t PackRecordSequence(uint64_t sequence, RecordType type) {
    return sequence | (static_cast<uint64_t>(type) << 56);
}
inline uint64_t RecordSequence(uint64_t packed) { return packed & kMaxRecordSequence; }
inline RecordType RecordKind(uint64_t packed) { return static_cast<RecordType>(packed >> 56); }
inline bool IsDeletion(RecordType type) {
    return type == RecordType::kDelete || type == RecordType::kSingleDelete;
}

// MSB-first, matching the existing 32-bit varint convention. Decoding checks
// overflow before shifting, including noncanonical inputs and the tenth byte.
inline size_t RecordVarint64Size(uint64_t value) {
    size_t size = 1;
    while (value >= 128) { value >>= 7; ++size; }
    return size;
}
inline size_t EncodeVarint64(uint8_t* out, size_t capacity, uint64_t value) {
    const size_t size = RecordVarint64Size(value);
    if (capacity < size) return 0;
    for (size_t i = 0; i < size; ++i) {
        out[i] = static_cast<uint8_t>((value >> (7 * (size - i - 1))) & 127);
        if (i + 1 != size) out[i] |= 128;
    }
    return size;
}
inline std::pair<uint64_t, size_t> DecodeVarint64(const uint8_t* in, size_t size) {
    uint64_t value = 0;
    for (size_t i = 0; i < size && i < 10; ++i) {
        if (value > (UINT64_MAX >> 7)) return {0, 0};
        value = (value << 7) | (in[i] & 127);
        if ((in[i] & 128) == 0) return {value, i + 1};
    }
    return {0, 0};
}

inline bool DecodeRecordTag(uint64_t tag, uint64_t base,
                            uint64_t& sequence, RecordType& type) {
    const uint64_t kind = tag & 7;
    if (kind < 1 || kind > 4 || base > kMaxRecordSequence ||
        (tag >> 3) > kMaxRecordSequence - base) return false;
    sequence = base + (tag >> 3);
    type = static_cast<RecordType>(kind - 1);
    return true;
}

// Keeps the existing four-slice writer shape: length, key, metadata, value.
// Typed metadata is the delta sequence/type followed by the value length.
struct EncodedRecordHeader {
    std::array<uint8_t, 10> key_length{};
    std::array<uint8_t, 15> metadata{};
    size_t key_length_bytes = 0;
    size_t metadata_bytes = 0;

    bool Encode(uint32_t format, uint64_t base, uint32_t key_size,
                uint32_t value_size, uint64_t sequence, RecordType type) {
        if (format != kLegacyRecordFormat && format != kTypedRecordFormat) return false;
        if (sequence > kMaxRecordSequence ||
            (IsDeletion(type) && value_size != 0)) return false;
        if (format == kLegacyRecordFormat) {
            if (type != RecordType::kPut || key_size == 0) return false;
            key_length_bytes = EncodeVarint(key_length.data(), key_length.size(), key_size);
            metadata_bytes = EncodeVarint(metadata.data(), metadata.size(), value_size);
        } else {
            if (sequence < base || static_cast<uint8_t>(type) > 3) return false;
            key_length_bytes = EncodeVarint64(key_length.data(), key_length.size(),
                                             uint64_t{key_size} + 1);
            const uint64_t tag = ((sequence - base) << 3) + static_cast<uint8_t>(type) + 1;
            metadata_bytes = EncodeVarint64(metadata.data(), metadata.size(), tag);
            metadata_bytes += EncodeVarint(metadata.data() + metadata_bytes,
                                           metadata.size() - metadata_bytes, value_size);
        }
        return key_length_bytes != 0 && metadata_bytes != 0;
    }
};

}  // namespace axiom
