#include "packed_stream_append.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <vector>

namespace {
void Reference(uint8_t* dst, size_t db, const uint8_t* src, size_t sb,
               size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const unsigned bit = (src[(sb + i) / 8] >> ((sb + i) & 7u)) & 1u;
        const uint8_t mask = static_cast<uint8_t>(1u << ((db + i) & 7u));
        dst[(db + i) / 8] = static_cast<uint8_t>(
            (dst[(db + i) / 8] & ~mask) | (bit ? mask : 0));
    }
    const size_t end = db + n;
    if (n != 0 && (end & 7u) != 0)
        dst[end / 8] &= static_cast<uint8_t>((1u << (end & 7u)) - 1u);
}

bool CheckSpan(size_t db, size_t sb, size_t n, std::mt19937_64& rng) {
    // Exact-sized source allocation: ASan detects even a one-byte overread.
    std::vector<uint8_t> src((sb + n + 7) / 8);
    for (auto& byte : src) byte = static_cast<uint8_t>(rng());
    std::vector<uint8_t> actual((db + n + 7) / 8 + 2, 0xa5);
    auto expected = actual;
    Reference(expected.data() + 1, db, src.data(), sb, n);
    axiom::detail::AppendPackedSpan(actual.data() + 1, db, src.data(), sb, n);
    return actual == expected;
}

bool CheckValue(size_t db, unsigned n, uint64_t value) {
    std::vector<uint8_t> actual((db + n + 7) / 8 + 2, 0xe7);
    auto expected = actual;
    uint8_t src[8];
    for (unsigned i = 0; i < 8; ++i)
        src[i] = static_cast<uint8_t>(value >> (8u * i));
    Reference(expected.data() + 1, db, src, 0, n);
    axiom::detail::AppendPackedValue(actual.data() + 1, db, value, n);
    return actual == expected;
}

bool CheckMixed(std::mt19937_64& rng) {
    constexpr size_t bytes = 16384;
    // Intentionally not initialized: suitable for a MemorySanitizer build.
    // Every output byte must be initialized by its first append, not read
    // before being overwritten. Reference storage is independent and zeroed.
    std::unique_ptr<uint8_t[]> actual(new uint8_t[bytes]);
    std::vector<uint8_t> expected(bytes, 0);
    std::vector<uint8_t> src(1024);
    for (auto& byte : src) byte = static_cast<uint8_t>(rng());
    size_t pos = 0;
    while (pos < (bytes - 1024) * 8) {
        if ((rng() & 1u) != 0) {
            const unsigned n = 1u + static_cast<unsigned>(rng() % 64);
            const uint64_t value = rng();
            uint8_t value_bytes[8];
            for (unsigned i = 0; i < 8; ++i)
                value_bytes[i] = static_cast<uint8_t>(value >> (8u * i));
            Reference(expected.data(), pos, value_bytes, 0, n);
            axiom::detail::AppendPackedValue(actual.get(), pos, value, n);
            pos += n;
        } else {
            const size_t n = 1u + rng() % 7000;
            const size_t sb = rng() & 7u;
            Reference(expected.data(), pos, src.data(), sb, n);
            axiom::detail::AppendPackedSpan(actual.get(), pos, src.data(), sb, n);
            pos += n;
        }
        if (!std::equal(expected.begin(), expected.begin() + (pos + 7) / 8,
                        actual.get())) return false;
        // Model a continuation-bit edit in an already-emitted resident run.
        const size_t patch_bit = rng() % pos;
        const uint8_t mask = static_cast<uint8_t>(1u << (patch_bit & 7u));
        actual[patch_bit / 8] ^= mask;
        expected[patch_bit / 8] ^= mask;
    }
    return true;
}
}  // namespace

int main() {
    std::mt19937_64 rng(1938791);
    size_t cases = 0;
    for (size_t db = 0; db < 8; ++db) {
        for (size_t sb = 0; sb < 8; ++sb) {
            for (size_t n = 0; n <= 160; ++n) {
                if (!CheckSpan(db, sb, n, rng)) return 1;
                ++cases;
            }
            for (size_t n : {4095u, 4096u, 4097u, 32759u, 32768u, 32777u}) {
                if (!CheckSpan(db, sb, n, rng)) return 2;
                ++cases;
            }
        }
        for (unsigned n = 0; n <= 64; ++n) {
            for (uint64_t value : {uint64_t{0}, UINT64_MAX, rng()}) {
                if (!CheckValue(db, n, value)) return 3;
                ++cases;
            }
        }
    }
    for (unsigned i = 0; i < 100; ++i) {
        if (!CheckMixed(rng)) return 4;
        ++cases;
    }
    std::cout << "packed append: " << cases
              << " exact-boundary/value/mixed-stream cases passed\n";
}
