#include "packed_route_bits.h"

#include <iostream>
#include <vector>

int main() {
    uint64_t random = UINT64_C(0x91fc54a8b26713de);
    for (size_t offset = 0; offset < 24; ++offset) {
        for (unsigned width = 0; width <= 64; ++width) {
            for (unsigned iteration = 0; iteration < 256; ++iteration) {
                random ^= random << 13;
                random ^= random >> 7;
                random ^= random << 17;
                const size_t bytes = (offset + width + 7) / 8;
                std::vector<uint8_t> actual(bytes, static_cast<uint8_t>(random >> 32));
                auto expected = actual;
                for (unsigned bit = 0; bit < width; ++bit) {
                    const size_t at = offset + bit;
                    const auto mask = static_cast<uint8_t>(1u << (at & 7u));
                    expected[at >> 3u] = static_cast<uint8_t>(
                        (expected[at >> 3u] & ~mask) |
                        (((random >> bit) & 1u) != 0 ? mask : 0));
                }
                axiom::detail::StorePackedRouteBits(actual.data(), offset, random, width);
                const uint64_t mask = width == 64 ? UINT64_MAX : (UINT64_C(1) << width) - 1u;
                if (actual != expected ||
                    axiom::detail::LoadPackedRouteBits(actual.data(), offset, width) != (random & mask)) {
                    std::cerr << "packed field mismatch offset=" << offset << " width=" << width << '\n';
                    return 1;
                }
            }
        }
    }
    // Compare the complete migration transformation with the original
    // bit-at-a-time definition, including drained widths and >64-bit entries.
    auto reference_store = [](std::vector<uint8_t>& out, size_t at,
                              uint64_t value, unsigned width) {
        for (unsigned bit = 0; bit < width; ++bit) {
            const uint8_t mask = static_cast<uint8_t>(1u << ((at + bit) & 7u));
            out[(at + bit) >> 3u] = static_cast<uint8_t>(
                (out[(at + bit) >> 3u] & ~mask) |
                (((value >> bit) & 1u) != 0 ? mask : 0));
        }
    };
    for (unsigned old_la : {1u, 5u, 6u, 7u, 13u, 31u, 55u, 56u}) {
        for (unsigned new_la : {1u, 5u, 6u, 8u, 14u, 32u, 55u, 56u}) {
            for (unsigned old_vb : {0u, 1u, 4u, 8u, 16u}) {
                for (unsigned new_vb : {old_vb, std::min(16u, old_vb + 1u)}) {
                    constexpr uint32_t count = 137;
                    const unsigned old_bpe = 1 + old_la + old_vb;
                    const unsigned new_bpe = 1 + new_la + new_vb;
                    std::vector<uint8_t> widths(size_t{1} << old_vb);
                    for (size_t value = 0; value < widths.size(); ++value)
                        widths[value] = static_cast<uint8_t>(value % (old_la + 1));
                    std::vector<uint8_t> source((count * old_bpe + 7) / 8, 0);
                    std::vector<uint8_t> expected((count * new_bpe + 7) / 8, 0);
                    for (uint32_t i = 0; i < count; ++i) {
                        random ^= random << 13;
                        random ^= random >> 7;
                        random ^= random << 17;
                        const uint64_t value = random & (widths.size() - 1);
                        const unsigned width = widths[value];
                        const uint64_t la = random & ((UINT64_C(1) << width) - 1u);
                        const uint64_t adjusted = width > new_la ? la >> (width - new_la) : la;
                        reference_store(source, size_t{i} * old_bpe, i % 3 == 0, 1);
                        reference_store(source, size_t{i} * old_bpe + 1, la, old_la);
                        reference_store(source, size_t{i} * old_bpe + 1 + old_la, value, old_vb);
                        reference_store(expected, size_t{i} * new_bpe, i % 3 == 0, 1);
                        reference_store(expected, size_t{i} * new_bpe + 1, adjusted, new_la);
                        reference_store(expected, size_t{i} * new_bpe + 1 + new_la, value, new_vb);
                    }
                    std::vector<uint8_t> actual(expected.size(), 0);
                    axiom::detail::RepackRouteEntryWidths(source.data(), actual.data(), count,
                        old_la, new_la, old_vb, new_vb, widths.data());
                    if (actual != expected) {
                        std::cerr << "width conversion mismatch la=" << old_la << "->" << new_la
                                  << " vb=" << old_vb << "->" << new_vb << '\n';
                        return 1;
                    }
                }
            }
        }
    }
    std::cout << "packed fields and width migrations preserve format and exact valid prefixes\n";
}
