#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace axiom::detail {

// Count physical contributors, not distinct values: different input positions
// may name the same route value and every set position still owns one witness.
// Match the general classifier by ignoring padding above input_count; the
// existing mutation-side provenance validation remains responsible for rejecting
// malformed padding. No input bytes are changed and no workspace is allocated.
inline uint64_t CountPublishedSourceRoutes(const uint8_t* masks,
                                          size_t record_count,
                                          size_t input_count) {
    if (record_count == 0 || input_count == 0) return 0;
    const size_t mask_bytes = input_count / 8u + (input_count % 8u != 0);
    if (masks == nullptr)
        throw std::invalid_argument("missing published route provenance");
    if (record_count > SIZE_MAX / mask_bytes)
        throw std::length_error("published route provenance is too large");

    uint64_t total = 0;
    // Prove the common accumulator cannot overflow once, outside the hot loop.
    // The checked fallback below still accepts sparse masks when this worst-
    // case bound does not fit; it does not reject based on the bound alone.
    const bool total_fits = record_count <= UINT64_MAX / input_count;
    if (total_fits && mask_bytes == 1) {
        const unsigned valid = (1u << input_count) - 1u;
        for (size_t i = 0; i < record_count; ++i)
            total += static_cast<unsigned>(__builtin_popcount(masks[i] & valid));
        return total;
    }
    if (total_fits && mask_bytes == 2) {
        const unsigned valid = (1u << input_count) - 1u;
        for (size_t i = 0; i < record_count; ++i) {
            // Byte assembly is unaligned-safe and independent of host endian.
            const unsigned bits = static_cast<unsigned>(masks[2u * i]) |
                (static_cast<unsigned>(masks[2u * i + 1u]) << 8u);
            total += static_cast<unsigned>(__builtin_popcount(bits & valid));
        }
        return total;
    }

    const size_t whole_bytes = input_count / 8u;
    const unsigned tail_bits = static_cast<unsigned>(input_count % 8u);
    auto add = [&](unsigned amount) {
        if (!total_fits && total > UINT64_MAX - amount)
            throw std::overflow_error("published route source count overflows");
        total += amount;
    };
    const uint8_t* record = masks;
    for (size_t i = 0; i < record_count; ++i, record += mask_bytes) {
        size_t byte = 0;
        for (; whole_bytes - byte >= sizeof(uint64_t); byte += sizeof(uint64_t)) {
            uint64_t bits;
            std::memcpy(&bits, record + byte, sizeof(bits));
            add(static_cast<unsigned>(__builtin_popcountll(bits)));
        }
        for (; byte < whole_bytes; ++byte)
            add(static_cast<unsigned>(__builtin_popcount(record[byte])));
        if (tail_bits != 0)
            add(static_cast<unsigned>(__builtin_popcount(
                record[whole_bytes] & ((1u << tail_bits) - 1u))));
    }
    return total;
}

}  // namespace axiom::detail
