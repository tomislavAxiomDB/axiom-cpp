#pragma once

#include "packed_route_bits.h"

namespace axiom::detail {

// Exclusive, unpublished destination only. Unlike a general bit-field store,
// this store never reads the destination, including the final partial byte.
// Kept as a compile-time policy so tests can count the actual store extents;
// the production writer has no observer state, counters or indirect calls.
struct PackedRouteStreamStore {
    static void Write(uint8_t* out, uint64_t word, unsigned bytes) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if (bytes == 8) {
            std::memcpy(out, &word, sizeof(word));
            return;
        }
        if (bytes >= 4) {
            const uint32_t part = static_cast<uint32_t>(word);
            std::memcpy(out, &part, sizeof(part));
            out += 4;
            word >>= 32u;
            bytes -= 4;
        }
        if (bytes >= 2) {
            const uint16_t part = static_cast<uint16_t>(word);
            std::memcpy(out, &part, sizeof(part));
            out += 2;
            word >>= 16u;
            bytes -= 2;
        }
        if (bytes != 0) *out = static_cast<uint8_t>(word);
#else
        for (unsigned byte = 0; byte < bytes; ++byte)
            out[byte] = static_cast<uint8_t>(word >> (8u * byte));
#endif
    }
};

// Append little-endian fields of 0..64 bits to a byte-aligned fresh payload.
// Bits are combined in a register, not read/modified in destination memory.
// Finish writes just the occupied bytes and zeroes unused high bits in the
// last byte. Every output byte is written exactly once. The caller supplies
// capacity, then zeroes any separate rounded-entry read padding as before.
template <class Store = PackedRouteStreamStore>
class PackedRouteStreamWriter : private Store {
public:
    explicit PackedRouteStreamWriter(uint8_t* out, Store store = {})
        : Store(store), out_(out) {}

    void Append(uint64_t value, unsigned width) {
        if (width == 0) return;
        if (width < 64) value &= (UINT64_C(1) << width) - 1u;
        const unsigned space = 64u - pending_bits_;
        pending_ |= value << pending_bits_;
        if (width < space) {
            pending_bits_ += width;
            return;
        }
        Store::Write(out_, pending_, 8);
        out_ += 8;
        pending_bits_ = width - space;
        // space64 is possible only when no residual bits remain.
        pending_ = pending_bits_ == 0 ? 0 : value >> space;
    }

    void Finish() {
        if (pending_bits_ == 0) return;
        const unsigned bytes = (pending_bits_ + 7u) >> 3u;
        Store::Write(out_, pending_, bytes);
        out_ += bytes;
        pending_ = 0;
        pending_bits_ = 0;
    }

private:
    uint8_t* out_;
    uint64_t pending_ = 0;
    unsigned pending_bits_ = 0;
};

static_assert(sizeof(PackedRouteStreamWriter<>) <= 32,
              "packed stream writer must remain fixed register-sized state");

// Forward run discovery is identical to CopyPackedRouteRuns, but the same
// loaded word is appended to a disjoint fresh destination stream. No source
// padding is required. On underrun return the valid extent and runend count
// for the caller's existing fatal conservation check; unsupported widths and
// empty requests do not touch either buffer.
template <class Store>
inline PackedRouteRunSpan CopyPackedRouteRunsToStream(
    PackedRouteStreamWriter<Store>& out, const uint8_t* src, size_t src_bit,
    uint32_t available_entries, uint32_t requested_runends,
    const PackedRouteRunCopyLayout& layout) {
    PackedRouteRunSpan result;
    if (requested_runends == 0 || available_entries == 0 || !layout.supported())
        return result;
    while (result.entries < available_entries && result.runends < requested_runends) {
        uint32_t entries = std::min(layout.entries_per_word,
                                    available_entries - result.entries);
        uint32_t bits = entries * layout.bits_per_entry;
        const uint64_t packed = LoadPackedRouteWord(src, src_bit, bits);
        uint64_t runends = packed & layout.runend_mask;
        const uint32_t found = static_cast<uint32_t>(__builtin_popcountll(runends));
        const uint32_t wanted = requested_runends - result.runends;
        if (found >= wanted) {
            for (uint32_t remaining = wanted; remaining > 1; --remaining)
                runends &= runends - 1u;
            const uint32_t last_bit = static_cast<uint32_t>(__builtin_ctzll(runends));
            entries = last_bit / layout.bits_per_entry + 1u;
            bits = entries * layout.bits_per_entry;
            result.runends += wanted;
        } else {
            result.runends += found;
        }
        out.Append(packed, bits);
        result.entries += entries;
        src_bit += bits;
    }
    return result;
}

// An unchanged suffix has a known bit extent and needs no runend scan.
template <class Store>
inline void AppendPackedRouteBits(PackedRouteStreamWriter<Store>& out,
                                  const uint8_t* src, size_t src_bit,
                                  size_t bits) {
    while (bits != 0) {
        const unsigned take = static_cast<unsigned>(std::min<size_t>(64, bits));
        out.Append(LoadPackedRouteWord(src, src_bit, take), take);
        src_bit += take;
        bits -= take;
    }
}

}  // namespace axiom::detail
