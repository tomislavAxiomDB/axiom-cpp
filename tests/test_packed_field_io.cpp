#include "packed_field_io.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace {
uint64_t ReferenceRead(const uint8_t* data, size_t off, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i)
        value |= uint64_t{(data[(off + i) / 8] >> ((off + i) & 7u)) & 1u} << i;
    return value;
}

void ReferenceWrite(uint8_t* data, size_t off, uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        const unsigned mask = 1u << ((off + i) & 7u);
        data[(off + i) / 8] = static_cast<uint8_t>(
            (data[(off + i) / 8] & ~mask) | (((value >> i) & 1u) ? mask : 0u));
    }
}
}  // namespace

int main() {
    std::mt19937_64 rng(0x91201813);
    uint64_t cases = 0;
    // Exact-size buffers put the field's last byte at the ASan boundary.
    // Arbitrary prefix/suffix bits detect updates that behave like appends.
    for (size_t off = 0; off < 128; ++off) {
        for (unsigned bits = 0; bits <= 64; ++bits) {
            for (unsigned pattern = 0; pattern < 8; ++pattern) {
                std::vector<uint8_t> actual((off + bits + 7) / 8);
                for (auto& byte : actual) byte = static_cast<uint8_t>(rng());
                const uint64_t read = ReferenceRead(actual.data(), off, bits);
                if (axiom::detail::ReadPackedField(actual.data(), off, bits) != read)
                    return 1;
                const uint64_t value = pattern == 0 ? 0 :
                    pattern == 1 ? UINT64_MAX : pattern == 2 ? 1 : rng();
                auto expected = actual;
                ReferenceWrite(expected.data(), off, value, bits);
                axiom::detail::WritePackedField(actual.data(), off, value, bits);
                if (actual != expected) return 2;
                ++cases;
            }
        }
    }
    const size_t page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    void* region = ::mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) return 3;
    auto* end = static_cast<uint8_t*>(region) + page;
    if (::mprotect(end, page, PROT_NONE) != 0) return 4;
    for (size_t off = 0; off < 8; ++off) {
        for (unsigned bits = 1; bits <= 64; ++bits) {
            const size_t bytes = (off + bits + 7) / 8;
            uint8_t* data = end - bytes;
            std::fill(data, end, uint8_t{0xa5});
            auto expected = std::vector<uint8_t>(data, end);
            if (axiom::detail::ReadPackedField(data, off, bits) !=
                ReferenceRead(data, off, bits)) return 5;
            const uint64_t value = rng();
            ReferenceWrite(expected.data(), off, value, bits);
            axiom::detail::WritePackedField(data, off, value, bits);
            if (!std::equal(expected.begin(), expected.end(), data)) return 6;
        }
    }
    if (::munmap(region, 2 * page) != 0) return 7;
    if (axiom::detail::ReadPackedField(nullptr, 0, 0) != 0) return 8;
    axiom::detail::WritePackedField(nullptr, 0, 0, 0);
    std::cout << "packed field I/O: " << cases << " exact-field cases passed\n";
}
